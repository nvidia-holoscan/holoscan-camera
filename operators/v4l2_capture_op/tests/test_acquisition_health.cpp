// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

// The stall rule and health publication every capture operator in this module shares. They are
// tested here because V4L2 is the operator that builds on every platform.

#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "acquisition_health/acquisition_health.hpp"
#include "sipl_capture_op/sipl_acquisition_health.hpp"

namespace holoscan::camera::acquisition_health {
namespace {

constexpr std::int64_t kMs = 1'000'000;

TEST(AcquisitionHealthStallTimeout, IsThreeFramePeriods) {
  EXPECT_EQ(stall_timeout_ns(100 * kMs), 300 * kMs);
  EXPECT_EQ(stall_timeout_ns_for_fps(10.0), 300 * kMs);
}

TEST(AcquisitionHealthStallTimeout, IsNeverShorterThanTheReadersCanObserve) {
  // A fast camera's three periods are shorter than the poll interval, below which no reader here
  // could tell a stall from an ordinary wait.
  EXPECT_EQ(stall_timeout_ns(5 * kMs), 100 * kMs);
  EXPECT_EQ(stall_timeout_ns_for_fps(120.0), 100 * kMs);
}

TEST(AcquisitionHealthStallTimer, CountsNothingBeforeTheFirstFrame) {
  // Bring-up is not a stall: a sensor that takes seconds to start would otherwise report a burst of
  // timeouts on every run.
  StallTimer stall{100 * kMs};
  EXPECT_EQ(stall.expired(0), 0U);
  EXPECT_EQ(stall.expired(10'000 * kMs), 0U);
}

TEST(AcquisitionHealthStallTimer, CountsEachExpiryOnce) {
  StallTimer stall{100 * kMs};
  EXPECT_EQ(stall.arrived(0), 0U);

  EXPECT_EQ(stall.expired(99 * kMs), 0U);
  EXPECT_EQ(stall.expired(100 * kMs), 1U);
  // Asked again within the same expiry, nothing new has happened.
  EXPECT_EQ(stall.expired(150 * kMs), 0U);
  EXPECT_EQ(stall.expired(200 * kMs), 1U);
}

TEST(AcquisitionHealthStallTimer, CountsEveryExpiryAStallSpannedWhenAskedLate) {
  // An operator that only learns of a stall from the frame that ends it still counts each expiry.
  StallTimer stall{100 * kMs};
  EXPECT_EQ(stall.arrived(0), 0U);
  EXPECT_EQ(stall.expired(350 * kMs), 3U);
}

TEST(AcquisitionHealthStallTimer, AFrameEndsTheStall) {
  StallTimer stall{100 * kMs};
  EXPECT_EQ(stall.arrived(0), 0U);
  EXPECT_EQ(stall.expired(250 * kMs), 2U);

  EXPECT_EQ(stall.arrived(260 * kMs), 0U);
  EXPECT_EQ(stall.expired(340 * kMs), 0U);
  EXPECT_EQ(stall.expired(360 * kMs), 1U);
}

TEST(AcquisitionHealthStallTimer, CountsAnExpiryTheArrivingFrameEnded) {
  // At 24 fps the timeout is 125 ms. A wait that gives up at 100 ms sees no expiry, and a frame
  // landing at 150 ms still ends a stall that passed 125 ms.
  StallTimer stall{stall_timeout_ns_for_fps(24.0)};
  EXPECT_EQ(stall.arrived(0), 0U);
  EXPECT_EQ(stall.expired(100 * kMs), 0U);
  EXPECT_EQ(stall.arrived(150 * kMs), 1U);
}

TEST(AcquisitionHealthStallTimer, ArrivalDoesNotRecountReportedExpiries) {
  StallTimer stall{100 * kMs};
  EXPECT_EQ(stall.arrived(0), 0U);
  EXPECT_EQ(stall.expired(250 * kMs), 2U);
  EXPECT_EQ(stall.arrived(260 * kMs), 0U);
  EXPECT_EQ(stall.arrived(410 * kMs), 1U);
}

TEST(AcquisitionHealthStallTimer, FollowsACameraThatSettlesAtALowerRate) {
  // Requested at 30 fps, delivering 7.5 fps as exposure auto-priority does in low light. Only the
  // first slow interval exceeds a timeout set from the requested rate.
  constexpr std::int64_t kRequested = 1'000 * kMs / 30;
  constexpr std::int64_t kDelivered = 4 * kRequested;
  StallTimer stall{stall_timeout_ns(kRequested)};
  EXPECT_EQ(stall.arrived_following_rate(0, kRequested), 0U);
  EXPECT_EQ(stall.arrived_following_rate(kDelivered, kRequested), 1U);
  std::uint64_t later = 0U;
  for (std::int64_t frame = 2; frame < 20; ++frame) {
    later += stall.arrived_following_rate(frame * kDelivered, kRequested);
  }
  EXPECT_EQ(later, 0U);
  EXPECT_EQ(stall.timeout_ns(), stall_timeout_ns(kDelivered));
}

TEST(AcquisitionHealthStallTimer, FollowingTheRateNeverDropsBelowTheRequestedPeriod) {
  constexpr std::int64_t kRequested = 100 * kMs;
  StallTimer stall{stall_timeout_ns(kRequested)};
  EXPECT_EQ(stall.arrived_following_rate(0, kRequested), 0U);
  // A frame early against the requested rate does not shorten the timeout.
  EXPECT_EQ(stall.arrived_following_rate(10 * kMs, kRequested), 0U);
  EXPECT_EQ(stall.timeout_ns(), stall_timeout_ns(kRequested));
  EXPECT_EQ(stall.expired(310 * kMs), 1U);
}

TEST(AcquisitionHealthStallTimer, KeepsCountingACameraSlowerThanItCanFollow) {
  // Requested at 30 fps, delivering one frame every 2 s. The followed period stops at four
  // requested periods, so every gap keeps counting rather than raising the next timeout.
  constexpr std::int64_t kRequested = 1'000 * kMs / 30;
  constexpr std::int64_t kGap = 2'000 * kMs;
  StallTimer stall{stall_timeout_ns(kRequested)};
  EXPECT_EQ(stall.arrived_following_rate(0, kRequested), 0U);
  // The first gap is timed against the requested rate's 100 ms timeout.
  EXPECT_EQ(stall.arrived_following_rate(kGap, kRequested), 20U);
  for (std::int64_t frame = 2; frame < 10; ++frame) {
    EXPECT_EQ(stall.arrived_following_rate(frame * kGap, kRequested), 5U);
  }
  EXPECT_EQ(stall.timeout_ns(), stall_timeout_ns(kMaximumFollowedFramePeriods * kRequested));
  EXPECT_LE(stall.timeout_ns(), 400 * kMs);

  // A camera that then stops is reported within one bounded timeout, not after the last gap.
  const std::int64_t last = 9 * kGap;
  EXPECT_EQ(stall.expired(last + stall.timeout_ns()), 1U);
}

TEST(AcquisitionHealthStallTimer, ResetTreatsTheNextStreamAsBringUp) {
  StallTimer stall{100 * kMs};
  EXPECT_EQ(stall.arrived(0), 0U);
  stall.reset();
  EXPECT_EQ(stall.expired(1'000 * kMs), 0U);
}

TEST(AcquisitionHealthStallTimer, StaysDisarmedUntilItHasATimeout) {
  StallTimer stall;
  EXPECT_EQ(stall.arrived(0), 0U);
  EXPECT_EQ(stall.expired(10'000 * kMs), 0U);

  stall.set_timeout(100 * kMs);
  EXPECT_EQ(stall.expired(10'000 * kMs), 100U);
}

TEST(AcquisitionHealthFramePeriod, IsTheShortestIntervalSeen) {
  FramePeriodEstimate period;
  EXPECT_FALSE(period.observe(0).has_value());
  EXPECT_EQ(period.observe(33 * kMs), 33 * kMs);
  // A stall lengthens an interval and must not lengthen the period with it.
  EXPECT_EQ(period.observe(533 * kMs), 33 * kMs);
  EXPECT_EQ(period.observe(565 * kMs), 32 * kMs);
}

TEST(AcquisitionHealthFramePeriod, IgnoresATimestampThatDoesNotAdvance) {
  FramePeriodEstimate period;
  static_cast<void>(period.observe(100 * kMs));
  EXPECT_FALSE(period.observe(100 * kMs).has_value());
  EXPECT_FALSE(period.observe(90 * kMs).has_value());
}

TEST(AcquisitionHealthFramePeriod, ResetForgetsTheRate) {
  FramePeriodEstimate period;
  static_cast<void>(period.observe(0));
  static_cast<void>(period.observe(10 * kMs));
  period.reset();
  EXPECT_FALSE(period.observe(20 * kMs).has_value());
}

// Stands in for Output<AcquisitionHealthT>, which needs a compiled graph to bind.
struct RecordingPort {
  std::vector<holoscan::schema::AcquisitionHealthT> records;
  std::vector<holoscan::EmitOptions> options;
  bool accept{true};
  unsigned attempts{};
  holoscan::ErrorCode rejection{holoscan::ErrorCode::kBackpressured};
  std::function<void()> during_emit;

  holoscan::expected<void, holoscan::Error> emit(holoscan::schema::AcquisitionHealthT value,
                                                 holoscan::EmitOptions emit_options) {
    ++attempts;
    if (during_emit) during_emit();
    if (!accept) {
      return holoscan::make_unexpected(holoscan::Error{rejection});
    }
    records.push_back(std::move(value));
    options.push_back(emit_options);
    return {};
  }
};

TEST(AcquisitionHealthPublish, PublishesOnlyWhenTheRecordChanged) {
  holoscan::sensor_io::SequenceTracker tracker;
  holoscan::sensor_io::HealthMonitor monitor;
  RecordingPort port;

  monitor.record(tracker.observe(1U), holoscan::SampleFlags::kNone, 1U, holoscan::TimePoint{});
  ASSERT_TRUE(publish_if_changed(port, monitor));
  monitor.record(tracker.observe(2U), holoscan::SampleFlags::kNone, 2U, holoscan::TimePoint{});
  ASSERT_TRUE(publish_if_changed(port, monitor));
  monitor.record_timeout();
  ASSERT_TRUE(publish_if_changed(port, monitor));

  ASSERT_EQ(port.records.size(), 2U);
  EXPECT_EQ(port.records[0].published, 1U);
  EXPECT_EQ(port.records[1].timeouts, 1U);
  EXPECT_EQ(port.records[1].published, 2U);
}

TEST(AcquisitionHealthPublish, KeepsARejectedRecordDueForTheNextActivation) {
  holoscan::sensor_io::SequenceTracker tracker;
  holoscan::sensor_io::HealthMonitor monitor;
  RecordingPort port;
  port.accept = false;

  monitor.record_drop(tracker.observe(1U));
  EXPECT_FALSE(publish_if_changed(port, monitor));
  EXPECT_TRUE(monitor.changed());

  port.accept = true;
  monitor.record_drop(tracker.observe(2U));
  ASSERT_TRUE(publish_if_changed(port, monitor));
  ASSERT_EQ(port.records.size(), 1U);
  // Cumulative, so the retry carries the drop the rejected attempt would have reported.
  EXPECT_EQ(port.records[0].dropped, 2U);
  EXPECT_FALSE(monitor.changed());
}

TEST(AcquisitionHealthPublish, CorrelatesTheRecordWithItsSample) {
  holoscan::sensor_io::SequenceTracker tracker;
  holoscan::sensor_io::HealthMonitor monitor;
  RecordingPort port;
  const holoscan::TimePoint captured{.timestamp_ns = 1234, .clock_id = holoscan::ClockId{7U}};

  monitor.record(tracker.observe(5U), holoscan::SampleFlags::kNone, 5U, captured);
  ASSERT_TRUE(publish_if_changed(port, monitor));

  ASSERT_EQ(port.options.size(), 1U);
  EXPECT_EQ(port.options[0].frame_id, 5U);
  EXPECT_EQ(port.options[0].capture_time, captured);
}

TEST(AcquisitionHealthPublish, LeavesAbsentCorrelationAbsent) {
  holoscan::sensor_io::HealthMonitor monitor;
  RecordingPort port;
  monitor.record_timeout();
  ASSERT_TRUE(publish_if_changed(port, monitor));

  ASSERT_EQ(port.options.size(), 1U);
  EXPECT_FALSE(port.options[0].frame_id.has_value());
  EXPECT_FALSE(port.options[0].capture_time.has_value());
}

TEST(AcquisitionHealthPollTimer, EmptyReadinessDoesNotArmOrResetTheStallClock) {
  PollStallTimer timer{33 * kMs};
  // Readability followed by EAGAIN provides no successful acquisition evidence.
  EXPECT_EQ(timer.waited(1'000 * kMs), 0U);
  timer.acquired();
  EXPECT_EQ(timer.waited(70 * kMs), 0U);
  // Another empty dequeue must not clear these 70 ms.
  EXPECT_EQ(timer.waited(40 * kMs), 1U);
  EXPECT_EQ(timer.waited(100 * kMs), 1U);
}

TEST(AcquisitionHealthPublish, EmptyDequeuePreservesTheFirstUsefulReport) {
  holoscan::sensor_io::SequenceTracker sequence;
  holoscan::sensor_io::HealthMonitor monitor;
  RecordingPort port;
  ASSERT_TRUE(publish_if_acquired(port, monitor, sequence));
  EXPECT_EQ(port.attempts, 0U);
  EXPECT_TRUE(monitor.changed());
  monitor.record(sequence.observe(1U), holoscan::SampleFlags::kNone, 1U, {});
  ASSERT_TRUE(publish_if_changed(port, monitor));
  ASSERT_EQ(port.records.size(), 1U);
  EXPECT_EQ(port.records.front().published, 1U);
  EXPECT_EQ(port.records.front().frame_id, 1U);
  monitor.record_timeout();
  ASSERT_TRUE(publish_if_acquired(port, monitor, sequence));
  ASSERT_EQ(port.records.size(), 2U);
  EXPECT_EQ(port.records.back().timeouts, 1U);
}

TEST(AcquisitionHealthPollTimer, GraphBackpressureDoesNotBecomeDeviceWaitTime) {
  PollStallTimer timer{33 * kMs};
  timer.acquired();
  EXPECT_EQ(timer.waited(33 * kMs), 0U);
  // A pending notification can spend seconds waiting for compute. Only the 33 ms device
  // poll above enters the clock; compute then confirms the dequeue and releases the reader.
  timer.acquired();
  EXPECT_EQ(timer.waited(33 * kMs), 0U);
  timer.acquired();
  // A real device wait is still reported, once per expiry, while the source remains silent.
  EXPECT_EQ(timer.waited(350 * kMs), 3U);
  EXPECT_EQ(timer.waited(0), 0U);
}

TEST(AcquisitionHealthStallTimer, BoundedPeriodIsNotTheTimeoutThreshold) {
  constexpr std::int64_t kRequested = 1'000 * kMs / 30;
  StallTimer timer{stall_timeout_ns(kRequested)};
  EXPECT_EQ(timer.arrived_following_rate(0, kRequested), 0U);
  EXPECT_EQ(timer.arrived_following_rate(200 * kMs, kRequested), 2U);
  EXPECT_EQ(timer.arrived_following_rate(400 * kMs, kRequested), 0U);
  EXPECT_EQ(timer.arrived_following_rate(2'400 * kMs, kRequested), 5U);
}

TEST(SIPLAcquisitionHealth, FallbackIdsDoNotEnterDeviceSequenceHistory) {
  SIPLAcquisitionHealth health;
  for (const auto [id, valid] : {std::pair{100U, true}, {2U, false}, {102U, true}}) {
    health.monitor.record(health.observe(id, valid, static_cast<std::int64_t>(id) * kMs),
                          holoscan::SampleFlags::kNone, id, {});
  }
  EXPECT_EQ(health.monitor.health().published, 3U);
  EXPECT_EQ(health.monitor.health().lost, 0U);
  EXPECT_EQ(health.monitor.health().regressions, 0U);
  const auto gap = health.observe(104U, true, 104 * kMs);
  EXPECT_EQ(gap.gap, 1U) << "real device sequence gaps must still be detected";
}

TEST(SIPLAcquisitionHealth, MissingTimestampBreaksTimingButPreservesLossAndLearnedPeriod) {
  SIPLAcquisitionHealth health;
  for (const auto [id, time] : {std::pair{1, 1'000}, {2, 1'100}, {11, 0}, {12, 1'330}}) {
    health.monitor.record(health.observe(id, true, time * kMs),
                          holoscan::SampleFlags::kNone, id, {});
  }
  EXPECT_EQ(health.monitor.health().published, 4U);
  EXPECT_EQ(health.monitor.health().lost, 8U);
  EXPECT_EQ(health.monitor.health().timeouts, 0U);
  EXPECT_EQ(health.stall.timeout_ns(), 300 * kMs);
  static_cast<void>(health.observe(13U, true, 1'680 * kMs));
  EXPECT_EQ(health.monitor.health().timeouts, 1U);
}

TEST(SIPLAcquisitionHealth, RegressingOrRepeatedTimestampsDoNotChargeTheRecoveryInterval) {
  for (const auto bad_time : {100, 1'100}) {
    SIPLAcquisitionHealth health;
    static_cast<void>(health.observe(1U, true, 1'000 * kMs));
    static_cast<void>(health.observe(2U, true, 1'100 * kMs));
    static_cast<void>(health.observe(3U, true, bad_time * kMs));
    static_cast<void>(health.observe(4U, true, 1'300 * kMs));
    EXPECT_EQ(health.monitor.health().timeouts, 0U);
    static_cast<void>(health.observe(5U, true, 1'650 * kMs));
    EXPECT_EQ(health.monitor.health().timeouts, 1U);
  }
}

TEST(SIPLAcquisitionHealth, SkippedServiceBuffersAreNotCameraStalls) {
  SIPLAcquisitionHealth health;
  static_cast<void>(health.observe(1U, true, 1'000 * kMs));
  static_cast<void>(health.observe(2U, true, 1'033 * kMs));
  static_cast<void>(health.observe(100U, true, 4'300 * kMs));
  EXPECT_EQ(health.monitor.health().timeouts, 0U);
  static_cast<void>(health.observe(101U, true, 4'400 * kMs));
  EXPECT_EQ(health.monitor.health().timeouts, 1U);
}

TEST(SIPLAcquisitionHealth, RestartBeginsANewEpochAndForgetsTimingEvidence) {
  SIPLAcquisitionHealth health;
  health.start();
  static_cast<void>(health.observe(1U, true, 1'000 * kMs));
  static_cast<void>(health.observe(2U, true, 1'033 * kMs));
  static_cast<void>(health.observe(3U, true, 1'400 * kMs));
  ASSERT_GT(health.monitor.health().timeouts, 0U);
  health.start();
  static_cast<void>(health.observe(1U, true, 2'000 * kMs));
  EXPECT_EQ(health.monitor.health().epoch, 1U);
  EXPECT_EQ(health.monitor.health().timeouts, 0U);
  EXPECT_FALSE(health.period.observe(2'000 * kMs).has_value());
}

TEST(AcquisitionHealthPublish, DoesNotRetryTerminalPublicationOutcomes) {
  for (const auto code : {holoscan::ErrorCode::kPublicationPartial,
                          holoscan::ErrorCode::kPublicationIndeterminate}) {
    holoscan::sensor_io::HealthMonitor monitor;
    RecordingPort port;
    port.accept = false;
    port.rejection = code;
    monitor.record_timeout();
    auto emitted = publish_if_changed(port, monitor);
    ASSERT_FALSE(emitted);
    EXPECT_EQ(emitted.error().code, code);
    EXPECT_FALSE(monitor.changed());
    EXPECT_TRUE(publish_if_changed(port, monitor));
    EXPECT_EQ(port.attempts, 1U);
    monitor.record_timeout();
    port.accept = true;
    ASSERT_TRUE(publish_if_changed(port, monitor));
    ASSERT_EQ(port.records.size(), 1U);
    EXPECT_EQ(port.records.back().timeouts, 2U);
  }
}

TEST(AcquisitionHealthPublish, WorkerCanUpdateTheMonitorDuringEmission) {
  holoscan::sensor_io::HealthMonitor monitor;
  std::mutex mutex;
  bool retry = false;
  bool worker_updated = false;
  RecordingPort port;
  monitor.record_timeout();
  port.during_emit = [&]() {
    std::thread worker([&]() {
      std::unique_lock lock(mutex, std::try_to_lock);
      if (!lock.owns_lock()) return;
      monitor.record_timeout();
      worker_updated = true;
    });
    worker.join();
  };
  ASSERT_TRUE(publish_if_changed(port, monitor, mutex, retry));
  EXPECT_TRUE(worker_updated);
  EXPECT_TRUE(monitor.changed()) << "updates after the snapshot must remain due";
  EXPECT_FALSE(retry);
  port.during_emit = {};
  ASSERT_TRUE(publish_if_changed(port, monitor, mutex, retry));
  ASSERT_EQ(port.records.size(), 2U);
  EXPECT_EQ(port.records[0].timeouts, 1U);
  EXPECT_EQ(port.records[1].timeouts, 2U);
}

TEST(AcquisitionHealthPublish, SharedMonitorRetriesOnlyPreSubmitRejections) {
  for (const auto code : {holoscan::ErrorCode::kBackpressured,
                          holoscan::ErrorCode::kPublicationPartial,
                          holoscan::ErrorCode::kPublicationIndeterminate}) {
    holoscan::sensor_io::HealthMonitor monitor;
    std::mutex mutex;
    bool retry = false;
    RecordingPort port;
    port.accept = false;
    port.rejection = code;
    EXPECT_FALSE(publish_if_changed(port, monitor, mutex, retry));
    EXPECT_EQ(retry, code == holoscan::ErrorCode::kBackpressured);
    port.accept = true;
    EXPECT_TRUE(publish_if_changed(port, monitor, mutex, retry));
    EXPECT_EQ(port.attempts, code == holoscan::ErrorCode::kBackpressured ? 2U : 1U);
    EXPECT_FALSE(retry);
  }
}

}  // namespace
}  // namespace holoscan::camera::acquisition_health
