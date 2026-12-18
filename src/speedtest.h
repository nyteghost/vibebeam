/**
 * @file src/speedtest.h
 * @brief Speed-test helpers: request parsing, admission control, rate metering and payload.
 */
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

namespace speedtest {
  constexpr std::uint64_t down_max_bytes = 256ull << 20;
  constexpr std::uint64_t up_max_bytes = 16ull << 20;

  /**
   * @brief Parse a requested download size in bytes.
   * @return nullopt for empty, non-numeric, zero or negative input; values above down_max_bytes are capped.
   */
  std::optional<std::uint64_t>
  parse_down_bytes(std::string_view arg);

  enum class admission_e {
    ok,
    busy,
    streaming
  };

  enum class leg_e : std::size_t { down, probe, upload, internet };

  // One identity, four parallel downloads plus a single 1-byte latency sample.
  // Keep counters host-wide so opening new TLS connections cannot reset limits.
  class admission_t {
  public:
    using clock = std::chrono::steady_clock;
    admission_e try_begin(std::size_t active_sessions, const std::string &client_id,
                          leg_e leg = leg_e::down, clock::time_point now = clock::now(),
                          std::string_view run_id = {});
    void end(const std::string &client_id, leg_e leg = leg_e::down);
    void cancel(std::string_view client_id, std::string_view run_id = {});
    bool cancelled() const { return stopping.load(std::memory_order_relaxed); }
    bool consume(std::size_t bytes, clock::time_point now = clock::now());

  private:
    std::mutex mutex;
    std::string holder;
    std::string internet_run;
    std::array<unsigned, 4> active {};
    std::atomic<bool> stopping {false};
    clock::time_point next_internet {}, refill {}, request_window {};
    unsigned requests {};
    // Direct transfers: 2 Gbit/s aggregate, with room for four 8 MiB upload completions.
    static constexpr double burst = 64 * 1024 * 1024;
    double budget = burst;
  };

  /**
   * @brief Process-wide admission instance.
   */
  admission_t &
  admission();

  /**
   * @brief Host-wide exclusive guard for the internet test: one at a time, whichever client asks.
   */
  class internet_gate_t {
  public:
    bool
    try_enter() {
      bool expected = false;
      return busy.compare_exchange_strong(expected, true);
    }

    void
    leave() {
      busy = false;
    }

  private:
    std::atomic<bool> busy {false};
  };

  /**
   * @brief Process-wide internet-test gate.
   */
  internet_gate_t &
  internet_gate();

  /**
   * @brief RAII holder: tries to enter in the constructor and leaves in the destructor if it did.
   */
  class internet_gate_holder_t {
  public:
    explicit internet_gate_holder_t(internet_gate_t &gate):
        gate {&gate},
        held {gate.try_enter()} {}
    internet_gate_holder_t(const internet_gate_holder_t &) = delete;
    internet_gate_holder_t &operator=(const internet_gate_holder_t &) = delete;
    ~internet_gate_holder_t() {
      if (held) gate->leave();
    }

    bool
    entered() const {
      return held;
    }

  private:
    internet_gate_t *gate;
    bool held;
  };

  /**
   * @brief Server-owned worker. Stop permanently closes admission and drains the response before HTTPS teardown.
   */
  class internet_worker_t {
  public:
    // The task must handle its own exceptions and observe the stop token.
    bool start(std::function<void(std::stop_token)> task);
    void stop();

  private:
    std::mutex mutex;
    bool stopping = false;
    std::jthread worker;
  };

  /**
   * @brief Measures throughput, ignoring bytes received during a warm-up period.
   */
  class rate_meter_t {
  public:
    rate_meter_t(std::chrono::steady_clock::time_point start, std::chrono::milliseconds warmup);

    void
    add(std::uint64_t bytes, std::chrono::steady_clock::time_point now);

    std::optional<double>
    mbps(std::chrono::steady_clock::time_point now) const;

  private:
    std::chrono::steady_clock::time_point start;
    std::chrono::steady_clock::time_point measure_start;
    std::uint64_t warm_bytes = 0;
    std::uint64_t measured_bytes = 0;
  };

  struct internet_result_t {
    std::optional<double> up_mbps;
    std::optional<double> down_mbps;
    std::string error;
  };

  /**
   * @brief Moves bytes in one direction until the deadline, reporting each chunk through on_bytes.
   * May throw; the caller treats that as a failed direction.
   */
  using transfer_fn = std::function<void(bool upload, std::chrono::steady_clock::time_point deadline, const std::function<void(std::uint64_t)> &on_bytes)>;

  /**
   * @brief Measure download then upload through transfer, each for per_direction, ignoring a 1 s warm-up.
   * A direction that moved no bytes or threw leaves its rate empty and is named in error.
   */
  internet_result_t
  run_internet_test(const transfer_fn &transfer, std::chrono::seconds per_direction = std::chrono::seconds(6), std::stop_token stop = {});

  /**
   * @brief Incompressible random payload, generated once.
   */
  const std::array<char, 64 * 1024> &
  payload();
}  // namespace speedtest
