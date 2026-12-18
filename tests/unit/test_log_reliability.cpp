#include "../tests_common.h"
#include "src/physical_display_baseline.h"
#include "src/repeated_failure_log.h"
#include "src/platform/linux/dmabuf_modifier_query.h"

using nlohmann::json;

TEST(PhysicalBaseline, DisabledMonitorIsNotActiveAndNullNamesUseIdentity) {
  const auto result = remote_display_topology::parse_physical_baseline(json::array({
    {{"device_id", "physical"}, {"friendly_name", nullptr}, {"info", nullptr}},
#ifdef _WIN32
    {{"device_id", "missing-origin"}, {"info", {{"primary", true}}}},
#endif
    {{"device_id", "active"}, {"friendly_name", nullptr},
     {"info", {{"primary", true}, {"origin_point", {{"x", -120}, {"y", 30}}}}}}
  }));
  ASSERT_TRUE(result);
#ifdef _WIN32
  // The Windows coordinator can only restore active displays with a known origin.
  ASSERT_EQ(result->size(), 1);
  EXPECT_EQ(result->front().x, -120);
  EXPECT_EQ(result->front().y, 30);
#else
  ASSERT_EQ(result->size(), 2);
  EXPECT_FALSE((*result)[0].active);
  EXPECT_FALSE((*result)[0].primary);
  EXPECT_EQ((*result)[0].label, "physical");
#endif
  EXPECT_EQ(result->back().label, "active");
  EXPECT_TRUE(result->back().active);
  EXPECT_TRUE(result->back().primary);
}

TEST(PhysicalBaseline, MalformedObservationCannotProducePartialReplacement) {
  const json good = {{"device_id", "one"}, {"info", {{"primary", false}}}};
  for (const auto &bad : {json(nullptr), json(7), json::object(), json {{"device_id", nullptr}},
                          json {{"device_id", "two"}, {"info", false}},
                          json {{"device_id", "two"}, {"info", {{"primary", nullptr}}}}}) {
    EXPECT_FALSE(remote_display_topology::parse_physical_baseline(json::array({good, bad})));
  }
  EXPECT_FALSE(remote_display_topology::parse_physical_baseline(json::array()));
  EXPECT_FALSE(remote_display_topology::parse_physical_baseline(json::array({good, good})));
  EXPECT_FALSE(remote_display_topology::parse_physical_baseline(nullptr));
}

TEST(RepeatedFailure, FirstChangedPeriodicAndRecoveryRemainVisible) {
  logging_policy::repeated_failure_t log;
  const auto start = std::chrono::steady_clock::time_point {};
  EXPECT_EQ(log.failure(0, start), 0);
  EXPECT_FALSE(log.failure(0, start + std::chrono::minutes {1}));
  EXPECT_EQ(log.failure(1, start + std::chrono::minutes {2}), 1);
  EXPECT_FALSE(log.failure(1, start + std::chrono::minutes {3}));
  EXPECT_EQ(log.failure(1, start + std::chrono::minutes {17}), 1);
  EXPECT_FALSE(log.failure(1, start + std::chrono::minutes {18}));
  EXPECT_EQ(log.recover(), 1);
  EXPECT_FALSE(log.recover());
  EXPECT_EQ(log.failure(1, start + std::chrono::minutes {19}), 0);
}

TEST(DmabufModifierQuery, DistinguishesExternalOnlyFromTwoDimensionalAndAbsent) {
  const auto query = [](int capacity, std::uint64_t *modifiers, unsigned int *external, int *count) {
    *count = 2;
    if (capacity) {
      modifiers[0] = 0;
      modifiers[1] = 7;
      external[0] = 1;
      external[1] = 0;
    }
    return true;
  };
  EXPECT_EQ((egl::query_modifier_support<std::uint64_t, unsigned int>(0, query)), egl::modifier_support_e::external_only);
  EXPECT_EQ((egl::query_modifier_support<std::uint64_t, unsigned int>(7, query)), egl::modifier_support_e::texture_2d);
  EXPECT_EQ((egl::query_modifier_support<std::uint64_t, unsigned int>(9, query)), egl::modifier_support_e::absent);
}

TEST(DmabufModifierQuery, RejectsUnboundedAndChangingDriverCounts) {
  for (const int initial : {-1, 0, 4097}) {
    int calls = 0;
    const auto query = [&](int, std::uint64_t *, unsigned int *, int *count) {
      ++calls;
      *count = initial;
      return true;
    };
    EXPECT_EQ((egl::query_modifier_support<std::uint64_t, unsigned int>(0, query)), egl::modifier_support_e::unknown);
    EXPECT_EQ(calls, 1);
  }
  for (const int returned : {-1, 2}) {
    const auto query = [&](int capacity, std::uint64_t *, unsigned int *, int *count) {
      *count = capacity ? returned : 1;
      return true;
    };
    EXPECT_EQ((egl::query_modifier_support<std::uint64_t, unsigned int>(0, query)), egl::modifier_support_e::unknown);
  }
  const auto failed = [](int, std::uint64_t *, unsigned int *, int *) { return false; };
  EXPECT_EQ((egl::query_modifier_support<std::uint64_t, unsigned int>(0, failed)), egl::modifier_support_e::unknown);
}

#include "src/stream_check_report.h"
#include <limits>

TEST(StreamingCheck, RequiresVerifiedViewPermissionAndOwnSession) {
  for (int mask = 0; mask < 8; ++mask) {
    EXPECT_EQ(stream_check::authorized(mask & 1, mask & 2, mask & 4), mask == 7);
  }
}

TEST(StreamingCheck, CaptureRejectsInactiveStaleAndMalformedObservations) {
  EXPECT_EQ(stream_check::capture_report(false, false, 300, 20, 40, 0)["status"], "unavailable");
  EXPECT_EQ(stream_check::capture_report(true, false, 300, 20, 40, 10.1)["status"], "unavailable");
  EXPECT_EQ(stream_check::capture_report(true, false, 300, 20, 40, -1)["status"], "unavailable");
  EXPECT_EQ(stream_check::capture_report(true, false, 0, 20, 40, 0)["status"], "unavailable");
  EXPECT_EQ(stream_check::capture_report(true, false, 300, std::numeric_limits<double>::quiet_NaN(), 40, 0)["status"], "unavailable");
  const auto valid = stream_check::capture_report(true, true, 300, 20, 40, 5);
  EXPECT_EQ(valid["path"], "linear_cpu_upload");
  EXPECT_EQ(valid["cpu_submission_mean_us"], 20);
  const auto report = stream_check::base_report();
  EXPECT_EQ(report["schema"], 1);
  EXPECT_FALSE(report.contains("logs"));
  EXPECT_FALSE(report.contains("client_uuid"));
}

TEST(StreamingCheck, SeparatesEncoderTargetPayloadAndSocketTraffic) {
  using namespace stream_check;
  EXPECT_EQ(session_report(std::nullopt)["status"], "unavailable");
  observations_t counters;
  auto initial = session_report(counters.snapshot());
  EXPECT_FALSE(initial.contains("applied_bitrate_kbps"));
  EXPECT_FALSE(initial.contains("encode_call_mean_ms"));
  counters.applied("nvenc", 80000);
  counters.encoded_bytes = 9000000;
  counters.encode_call_us = 90000;
  counters.encode_call_samples = 60;
  auto sample = counters.snapshot();
  sample.sent_bytes = 12000000;
  sample.send_failed_frames = 2;
  sample.elapsed_ms = 1000;
  sample.stress_session = "generation";
  auto report = session_report(sample);
  EXPECT_EQ(report.at("encoder"), "nvenc");
  EXPECT_EQ(report.at("applied_bitrate_kbps"), 80000);
  EXPECT_EQ(report.at("encoded_bytes"), 9000000);
  EXPECT_EQ(report.at("sent_bytes"), 12000000);
  EXPECT_EQ(report.at("send_failed_frames"), 2);
  EXPECT_EQ(report.at("encode_call_mean_ms"), 1.5);
  EXPECT_FALSE(report.contains("packet_loss"));
  EXPECT_FALSE(report.contains("client_uuid"));
  EXPECT_EQ(report.at("stress_session"), "generation");
  counters.applied("nvenc", 60000);
  EXPECT_EQ(counters.snapshot().applied_bitrate_kbps, 60000);
}
