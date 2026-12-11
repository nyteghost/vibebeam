#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace stream_check {
  // Read-only samples are approximate across counters. They have different producers
  // (encoder and sender) and do not establish frame-level correspondence.
  struct sample_t {
    // Opaque generation guard. Transport only. Never persist or export.
    std::string stress_session;
    std::string encoder;
    int applied_bitrate_kbps {};
    std::uint64_t encoded_bytes {}, encoded_frames {}, capture_inputs {};
    std::uint64_t encode_call_samples {}, encode_call_us {}, dropped_submissions {};
    std::uint64_t sent_frames {}, sent_bytes {}, sent_packets {}, send_failed_frames {};
    std::int64_t elapsed_ms {};
    double host_processing_ms {};
  };

  // One per stream. Never take a metadata lock on the frame path.
  struct observations_t {
    std::atomic<std::uint64_t> encoded_bytes {}, encoded_frames {}, capture_inputs {};
    std::atomic<std::uint64_t> encode_call_samples {}, encode_call_us {}, dropped_submissions {};

    // Publish only after successful creation or live reconfiguration. An accepted
    // HTTP request can still be pending, superseded, or require a rebuild.
    void applied(std::string_view implementation, int kbps) {
      std::lock_guard lock {metadata};
      encoder = implementation;
      target = kbps;
    }

    void encoding_time(std::chrono::steady_clock::time_point start) {
      using namespace std::chrono;
      const auto elapsed = duration_cast<microseconds>(steady_clock::now() - start);
      encode_call_us.fetch_add(elapsed.count(), std::memory_order_relaxed);
      encode_call_samples.fetch_add(1, std::memory_order_relaxed);
    }

    sample_t snapshot() const {
      sample_t sample;
      {
        std::lock_guard lock {metadata};
        sample.encoder = encoder;
        sample.applied_bitrate_kbps = target;
      }
      sample.encoded_bytes = encoded_bytes.load(std::memory_order_relaxed);
      sample.encoded_frames = encoded_frames.load(std::memory_order_relaxed);
      sample.capture_inputs = capture_inputs.load(std::memory_order_relaxed);
      sample.encode_call_samples = encode_call_samples.load(std::memory_order_relaxed);
      sample.encode_call_us = encode_call_us.load(std::memory_order_relaxed);
      sample.dropped_submissions = dropped_submissions.load(std::memory_order_relaxed);
      return sample;
    }

  private:
    mutable std::mutex metadata;
    std::string encoder;
    int target {};
  };
}
