/**
 * @file tests/unit/test_speedtest.cpp
 * @brief Test src/speedtest.*.
 */
#include <src/speedtest.h>

#include "../tests_common.h"

#include <algorithm>
#include <chrono>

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
