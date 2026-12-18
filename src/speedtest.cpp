/**
 * @file src/speedtest.cpp
 * @brief Speed-test helpers: request parsing, admission control, rate metering and payload.
 */
#include "speedtest.h"

#include <algorithm>
#include <charconv>
#include <exception>
#include <memory>
#include <random>
#include <utility>

namespace speedtest {
  std::optional<std::uint64_t>
  parse_down_bytes(std::string_view arg) {
    if (arg.empty()) {
      return std::nullopt;
    }
    // Digits only: rejects signs, whitespace and other garbage.
    if (!std::all_of(arg.begin(), arg.end(), [](char c) { return c >= '0' && c <= '9'; })) {
      return std::nullopt;
    }
    std::uint64_t value = 0;
    auto [ptr, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), value);
    if (ec == std::errc::result_out_of_range) {
      return down_max_bytes;
    }
    if (ec != std::errc() || value == 0) {
      return std::nullopt;
    }
    return std::min(value, down_max_bytes);
  }

  admission_e admission_t::try_begin(std::size_t active_sessions, const std::string &client_id,
                                     leg_e leg, clock::time_point now, std::string_view run_id) {
    if (active_sessions > 0) return admission_e::streaming;
    std::lock_guard lock(mutex);
    if (client_id.empty() || (!holder.empty() && (holder != client_id || cancelled()))) return admission_e::busy;
    auto &count = active.at(static_cast<std::size_t>(leg));
    const unsigned limit = leg == leg_e::down || leg == leg_e::upload ? 4 : 1;
    if (count >= limit || (leg == leg_e::internet && now < next_internet)) return admission_e::busy;
    if (now >= request_window) {
      request_window = now + std::chrono::seconds(1);
      requests = 0;
    }
    if (requests >= 96) return admission_e::busy;
    if (leg == leg_e::internet) {
      internet_run = run_id;
      next_internet = now + std::chrono::seconds(30);
    }
    if (holder.empty()) {
      holder = client_id;
      stopping.store(false, std::memory_order_relaxed);
    }
    ++requests;
    ++count;
    return admission_e::ok;
  }

  void admission_t::end(const std::string &client_id, leg_e leg) {
    std::lock_guard lock(mutex);
    auto &count = active.at(static_cast<std::size_t>(leg));
    if (!count || holder != client_id) return;
    --count;
    if (leg == leg_e::internet) internet_run.clear();
    if (std::none_of(active.begin(), active.end(), [](auto n) { return n != 0; })) holder.clear();
  }

  void admission_t::cancel(std::string_view client_id, std::string_view run_id) {
    std::lock_guard lock(mutex);
    if (!holder.empty() && holder == client_id && run_id == internet_run) stopping.store(true, std::memory_order_relaxed);
  }

  bool admission_t::consume(std::size_t bytes, clock::time_point now) {
    std::lock_guard lock(mutex);
    if (holder.empty() || cancelled()) return false;
    if (now > refill) {
      budget = std::min(burst, budget + std::chrono::duration<double>(now - refill).count() * 250'000'000.0);
      refill = now;
    }
    if (budget < bytes) return false;
    budget -= bytes;
    return true;
  }

  admission_t &
  admission() {
    static admission_t instance;
    return instance;
  }

  internet_gate_t &
  internet_gate() {
    static internet_gate_t instance;
    return instance;
  }

  bool internet_worker_t::start(std::function<void(std::stop_token)> task) {
    std::lock_guard lock {mutex};
    if (stopping) return false;
    auto gate = std::make_unique<internet_gate_holder_t>(internet_gate());
    if (!gate->entered()) return false;

    // Only a finished task can have released the gate. Never queue behind a live transfer.
    if (worker.joinable()) worker.join();
    worker = std::jthread([gate = std::move(gate), task = std::move(task)](std::stop_token stop) {
      task(stop);
    });
    return true;
  }

  void internet_worker_t::stop() {
    std::jthread draining;
    {
      std::lock_guard lock {mutex};
      stopping = true;
      draining = std::move(worker);
    }
    // Stop callbacks and response destruction must run outside the admission lock.
    if (draining.joinable()) {
      draining.request_stop();
      draining.join();
    }
  }

  rate_meter_t::rate_meter_t(std::chrono::steady_clock::time_point start, std::chrono::milliseconds warmup):
      start {start},
      measure_start {start + warmup} {}

  void
  rate_meter_t::add(std::uint64_t bytes, std::chrono::steady_clock::time_point now) {
    if (now >= measure_start) {
      measured_bytes += bytes;
    }
    else {
      warm_bytes += bytes;
    }
  }

  std::optional<double>
  rate_meter_t::mbps(std::chrono::steady_clock::time_point now) const {
    std::uint64_t bytes;
    std::chrono::steady_clock::time_point from;
    if (measured_bytes > 0) {
      bytes = measured_bytes;
      from = measure_start;
    }
    else if (warm_bytes > 0) {
      bytes = warm_bytes;
      from = start;
    }
    else {
      return std::nullopt;
    }
    const std::chrono::duration<double> window = now - from;
    if (window.count() <= 0.0) {
      return std::nullopt;
    }
    return static_cast<double>(bytes) * 8.0 / window.count() / 1e6;
  }

  internet_result_t
  run_internet_test(const transfer_fn &transfer, std::chrono::seconds per_direction, std::stop_token stop) {
    internet_result_t result;
    const auto measure = [&](bool upload) -> std::optional<double> {
      const char *label = upload ? "upload" : "download";
      const auto start = std::chrono::steady_clock::now();
      rate_meter_t meter {start, std::chrono::seconds(1)};
      std::string failure;
      try {
        transfer(upload, start + per_direction, [&](std::uint64_t bytes) {
          meter.add(bytes, std::chrono::steady_clock::now());
        });
      }
      catch (const std::exception &e) {
        failure = e.what();
      }
      catch (...) {
        failure = "unknown error";
      }
      // A direction whose transfer threw is a failed measurement, whatever bytes arrived first.
      const auto rate = failure.empty() ? meter.mbps(std::chrono::steady_clock::now()) : std::nullopt;
      if (!rate) {
        if (!result.error.empty()) {
          result.error += "; ";
        }
        result.error += std::string(label) + ": " + (failure.empty() ? "no data received" : failure);
      }
      return rate;
    };
    if (!stop.stop_requested()) result.down_mbps = measure(false);
    if (!stop.stop_requested()) result.up_mbps = measure(true);
    return result;
  }

  const std::array<char, 64 * 1024> &
  payload() {
    static const std::array<char, 64 * 1024> data = [] {
      std::array<char, 64 * 1024> buf {};
      std::mt19937_64 rng {0x5eed5eedULL};
      for (std::size_t i = 0; i < buf.size(); i += sizeof(std::uint64_t)) {
        const std::uint64_t v = rng();
        std::copy_n(reinterpret_cast<const char *>(&v), sizeof(v), buf.begin() + i);
      }
      return buf;
    }();
    return data;
  }
}  // namespace speedtest
