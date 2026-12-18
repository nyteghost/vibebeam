/**
 * @file tests/unit/test_speedtest.cpp
 * @brief Test src/speedtest.*.
 */
#include <src/speedtest.h>

#include "../tests_common.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;

TEST(SpeedtestParse, ParseDownBytes) {
  EXPECT_EQ(speedtest::parse_down_bytes("1048576"), 1048576u);
  EXPECT_EQ(speedtest::parse_down_bytes(""), std::nullopt);
  EXPECT_EQ(speedtest::parse_down_bytes("0"), std::nullopt);
  EXPECT_EQ(speedtest::parse_down_bytes("-5"), std::nullopt);
  EXPECT_EQ(speedtest::parse_down_bytes("abc"), std::nullopt);
  EXPECT_EQ(speedtest::parse_down_bytes("999999999999"), speedtest::down_max_bytes);
}

TEST(SpeedtestAdmission, AdmissionStreamingWins) {
  speedtest::admission_t a;
  EXPECT_EQ(a.try_begin(1, "a"), speedtest::admission_e::streaming);
  EXPECT_EQ(a.try_begin(0, "a"), speedtest::admission_e::ok);
  EXPECT_EQ(a.try_begin(0, "b"), speedtest::admission_e::busy);
  EXPECT_EQ(a.try_begin(1, "b"), speedtest::admission_e::streaming);
}

TEST(SpeedtestAdmission, AdmissionSameClientShares) {
  speedtest::admission_t a;
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(a.try_begin(0, "a"), speedtest::admission_e::ok);
  }
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(a.try_begin(0, "b"), speedtest::admission_e::busy);
    a.end("a");
  }
  EXPECT_EQ(a.try_begin(0, "b"), speedtest::admission_e::ok);
}

TEST(SpeedtestAdmission, AdmissionReleasesOnEnd) {
  speedtest::admission_t a;
  EXPECT_EQ(a.try_begin(0, "a"), speedtest::admission_e::ok);
  a.end("zzz");
  EXPECT_EQ(a.try_begin(0, "b"), speedtest::admission_e::busy);
  a.end("a");
  EXPECT_EQ(a.try_begin(0, "b"), speedtest::admission_e::ok);
}

TEST(SpeedtestRate, RateMeterIgnoresWarmup) {
  auto t0 = std::chrono::steady_clock::now();
  speedtest::rate_meter_t m(t0, 1s);
  m.add(10'000'000, t0 + 500ms);
  m.add(6'000'000, t0 + 2s);
  m.add(6'000'000, t0 + 3s);
  auto r = m.mbps(t0 + 3s);
  ASSERT_TRUE(r.has_value());
  EXPECT_NEAR(*r, 48.0, 0.01);
}

TEST(SpeedtestRate, RateMeterFallsBackWhenOnlyWarmup) {
  auto t0 = std::chrono::steady_clock::now();
  speedtest::rate_meter_t m(t0, 1s);
  m.add(1'000'000, t0 + 500ms);
  auto r = m.mbps(t0 + 2s);
  ASSERT_TRUE(r.has_value());
  EXPECT_NEAR(*r, 4.0, 0.01);
}

TEST(SpeedtestRate, RateMeterNoBytes) {
  auto t0 = std::chrono::steady_clock::now();
  speedtest::rate_meter_t m(t0, 1s);
  EXPECT_EQ(m.mbps(t0 + 6s), std::nullopt);
}

TEST(SpeedtestPayload, PayloadIsNotZeros) {
  const auto &p = speedtest::payload();
  EXPECT_LT(std::count(p.begin(), p.end(), 0), 1024);
}

TEST(SpeedtestInternet, InternetTestUsesFakeTransfer) {
  const speedtest::transfer_fn fake = [](bool upload, std::chrono::steady_clock::time_point deadline, const std::function<void(std::uint64_t)> &on_bytes) {
    if (upload) {
      return;
    }
    std::this_thread::sleep_for(1100ms);
    on_bytes(12'000'000);
    std::this_thread::sleep_until(deadline);
  };
  const auto result = speedtest::run_internet_test(fake, 2s);
  ASSERT_TRUE(result.down_mbps.has_value());
  EXPECT_NEAR(*result.down_mbps, 96.0, 96.0 * 0.15);
  EXPECT_EQ(result.up_mbps, std::nullopt);
  EXPECT_NE(result.error.find("upload"), std::string::npos);
  EXPECT_EQ(result.error.find("download"), std::string::npos);
}

TEST(SpeedtestInternet, ThrowingTransferIsReportedNotPropagated) {
  const speedtest::transfer_fn fake = [](bool, std::chrono::steady_clock::time_point, const std::function<void(std::uint64_t)> &) {
    throw std::runtime_error("boom");
  };
  const auto result = speedtest::run_internet_test(fake, 1s);
  EXPECT_EQ(result.down_mbps, std::nullopt);
  EXPECT_EQ(result.up_mbps, std::nullopt);
  EXPECT_NE(result.error.find("download"), std::string::npos);
  EXPECT_NE(result.error.find("upload"), std::string::npos);
}

TEST(SpeedtestInternet, TransferThatThrowsAfterBytesHasNoRate) {
  const speedtest::transfer_fn fake = [](bool upload, std::chrono::steady_clock::time_point, const std::function<void(std::uint64_t)> &on_bytes) {
    on_bytes(1000);
    if (!upload) {
      throw std::runtime_error("HTTP 403");
    }
  };
  const auto result = speedtest::run_internet_test(fake, 1s);
  EXPECT_EQ(result.down_mbps, std::nullopt);
  EXPECT_NE(result.error.find("download: HTTP 403"), std::string::npos);
  EXPECT_TRUE(result.up_mbps.has_value());
}

TEST(SpeedtestInternet, ShutdownDrainsEitherDirectionAndClosesAdmission) {
  for (bool block_upload : {false, true}) {
    SCOPED_TRACE(block_upload);
    std::promise<void> entered;
    auto ready = entered.get_future();
    auto response = std::make_shared<int>(0);
    std::weak_ptr<int> pending = response;
    int directions = 0;
    bool cancelled = false;
    speedtest::internet_worker_t worker;
    ASSERT_TRUE(worker.start([&, response](std::stop_token stop) {
      speedtest::run_internet_test([&](bool upload, auto deadline, const auto &) {
        ++directions;
        if (upload != block_upload) return;
        std::promise<void> wake;
        auto signal = wake.get_future();
        std::stop_callback interrupt(stop, [&] { wake.set_value(); });
        entered.set_value();
        cancelled = signal.wait_until(deadline) == std::future_status::ready;
      }, 3s, stop);
    }));
    response.reset();
    ASSERT_EQ(ready.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(pending.expired());
    EXPECT_FALSE(worker.start([](std::stop_token) {}));
    const auto before = std::chrono::steady_clock::now();
    worker.stop();
    EXPECT_LT(std::chrono::steady_clock::now() - before, 1s);
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(directions, block_upload ? 2 : 1);
    EXPECT_TRUE(pending.expired());
    EXPECT_FALSE(worker.start([](std::stop_token) {}));
    speedtest::internet_gate_holder_t next {speedtest::internet_gate()};
    EXPECT_TRUE(next.entered());
  }
}

TEST(SpeedtestInternet, CompletedWorkerCanServeAnotherTest) {
  int completed = 0;
  speedtest::internet_worker_t worker;
  for (int i = 0; i < 2; ++i) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!worker.start([&](std::stop_token) { ++completed; })) {
      ASSERT_LT(std::chrono::steady_clock::now(), deadline);
      std::this_thread::sleep_for(1ms);
    }
  }
  worker.stop();
  EXPECT_EQ(completed, 2);
}

TEST(SpeedtestInternetGate, AllowsOneHolderAtATime) {
  speedtest::internet_gate_t gate;
  EXPECT_TRUE(gate.try_enter());
  EXPECT_FALSE(gate.try_enter());
  gate.leave();
  EXPECT_TRUE(gate.try_enter());
}

TEST(SpeedtestInternetGate, HolderReleasesOnDestruction) {
  speedtest::internet_gate_t gate;
  {
    speedtest::internet_gate_holder_t holder {gate};
    EXPECT_TRUE(holder.entered());
    speedtest::internet_gate_holder_t second {gate};
    EXPECT_FALSE(second.entered());
  }
  EXPECT_TRUE(gate.try_enter());
}

TEST(SpeedtestAdmission, OneProbeBoundedParallelTransfersAndOwnerOnlyCancellation) {
  using namespace speedtest;
  admission_t a;
  EXPECT_EQ(a.try_begin(0, ""), admission_e::busy);
  for (int i = 0; i < 4; ++i) EXPECT_EQ(a.try_begin(0, "a"), admission_e::ok);
  EXPECT_EQ(a.try_begin(0, "a"), admission_e::busy);
  EXPECT_EQ(a.try_begin(0, "a", leg_e::probe), admission_e::ok);
  EXPECT_EQ(a.try_begin(0, "a", leg_e::probe), admission_e::busy);
  a.cancel("b");
  EXPECT_FALSE(a.cancelled());
  a.cancel("a");
  EXPECT_TRUE(a.cancelled());
  EXPECT_FALSE(a.consume(1));
  EXPECT_EQ(a.try_begin(0, "a", leg_e::upload), admission_e::busy);
  for (int i = 0; i < 4; ++i) a.end("a");
  EXPECT_EQ(a.try_begin(0, "b"), admission_e::busy);
  a.end("a", leg_e::probe);
  EXPECT_EQ(a.try_begin(0, "b"), admission_e::ok);
  EXPECT_FALSE(a.cancelled());
}

TEST(SpeedtestAdmission, CrossConnectionCooldownRequestAndTrafficLimits) {
  using namespace speedtest;
  admission_t a;
  const auto now = admission_t::clock::now();
  EXPECT_EQ(a.try_begin(0, "a", leg_e::internet, now), admission_e::ok);
  a.end("a", leg_e::internet);
  EXPECT_EQ(a.try_begin(0, "b", leg_e::internet, now + 1s), admission_e::busy);
  EXPECT_EQ(a.try_begin(0, "b", leg_e::internet, now + 31s), admission_e::ok);
  EXPECT_TRUE(a.consume(64u << 20, now + 31s));
  EXPECT_FALSE(a.consume(1, now + 31s));
  EXPECT_TRUE(a.consume(250000, now + 31s + 1ms));
  a.end("b", leg_e::internet);
  for (int i = 0; i < 96; ++i) {
    EXPECT_EQ(a.try_begin(0, "a", leg_e::down, now + 32s), admission_e::ok);
    a.end("a");
  }
  EXPECT_EQ(a.try_begin(0, "b", leg_e::down, now + 32s), admission_e::busy);
  EXPECT_EQ(a.try_begin(0, "b", leg_e::down, now + 33s), admission_e::ok);
}

TEST(SpeedtestAdmission, ConcurrentRequestsRespectGlobalSlots) {
  using namespace speedtest;
  admission_t a;
  std::atomic<int> admitted {};
  {
    std::array<std::jthread, 24> clients;
    for (auto &client : clients) {
      client = std::jthread([&] {
        if (a.try_begin(0, "a") == admission_e::ok) ++admitted;
      });
    }
  }
  EXPECT_EQ(admitted.load(), 4);
}

TEST(SpeedtestAdmission, LateCancellationCannotStopAnotherInternetRun) {
  using namespace speedtest;
  admission_t a;
  const auto now = admission_t::clock::now();
  ASSERT_EQ(a.try_begin(0, "pc", leg_e::internet, now, "new"), admission_e::ok);
  a.cancel("pc", "old");
  a.cancel("other", "new");
  EXPECT_FALSE(a.cancelled());
  a.cancel("pc", "new");
  EXPECT_TRUE(a.cancelled());
  a.end("pc", leg_e::internet);
  ASSERT_EQ(a.try_begin(0, "pc"), admission_e::ok);
  a.cancel("pc", "new");
  EXPECT_FALSE(a.cancelled());
}
