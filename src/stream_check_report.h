#pragma once
#include <nlohmann/json.hpp>
#include <cmath>
#include <optional>
#include "stream_observation.h"

namespace stream_check {
  inline bool authorized(bool verified_certificate, bool view_permission, bool own_session) {
    return verified_certificate && view_permission && own_session;
  }

  inline nlohmann::json capture_report(bool active, bool cpu_upload, unsigned samples, double mean_us, double max_us, double age_seconds) {
    if (!active || !samples || !std::isfinite(age_seconds) || age_seconds < 0 || age_seconds > 10 ||
        !std::isfinite(mean_us) || mean_us < 0 || !std::isfinite(max_us) || max_us < 0) return {{"status", "unavailable"}};
    return {{"status", "observed"}, {"scope", "host-wide managed capture; not attributed to this client"},
      {"path", cpu_upload ? "linear_cpu_upload" : "egl_gpu_import"}, {"samples", samples},
      {"cpu_submission_mean_us", mean_us}, {"cpu_submission_max_us", max_us}, {"age_seconds", age_seconds}};
  }

  inline nlohmann::json session_report(const std::optional<sample_t> &sample) {
    if (!sample) return {{"status", "unavailable"}};
    const auto &s = *sample;
    nlohmann::json report {
      {"status", "observed"}, {"scope", "paired client video session"},
      {"elapsed_ms", s.elapsed_ms}, {"encoded_bytes", s.encoded_bytes}, {"encoded_frames", s.encoded_frames},
      {"sent_frames", s.sent_frames}, {"sent_packets", s.sent_packets}, {"sent_bytes", s.sent_bytes},
      {"send_failed_frames", s.send_failed_frames}
    };
    if (s.host_processing_ms > 0) report["host_processing_ms"] = s.host_processing_ms;
    if (!s.encoder.empty() && s.applied_bitrate_kbps > 0) {
      if (!s.stress_session.empty()) report["stress_session"] = s.stress_session;
      report["encoder"] = s.encoder;
      report["applied_bitrate_kbps"] = s.applied_bitrate_kbps;
      report["capture_inputs"] = s.capture_inputs;
      if (s.dropped_submissions) report["dropped_submissions"] = s.dropped_submissions;
    }
    if (s.encode_call_samples) {
      report["encode_call_samples"] = s.encode_call_samples;
      report["encode_call_mean_ms"] = s.encode_call_us / 1000.0 / s.encode_call_samples;
    }
    return report;
  }

  // Fixed allowlist: never include raw logs, certificates, addresses, account
  // names, commands, environment variables or another client's identity.
  inline nlohmann::json base_report() {
    return {{"schema", 1}, {"status", "available"}, {"paired_client_has_session", true},
      {"capture", {{"status", "unavailable"}}},
      {"audio", {{"status", "needs_confirmation"}}},
      {"display_restoration", {{"status", "needs_confirmation"}}},
      {"cursor", {{"status", "needs_confirmation"}}}};
  }
}
