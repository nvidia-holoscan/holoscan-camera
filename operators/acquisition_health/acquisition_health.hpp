// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file
/// @brief The stall rule and health publication shared by every capture operator in this module.
///
/// \ref holoscan::sensor_io::HealthMonitor counts a timeout once per expiry of the operator's own
/// frame timeout and leaves the length of that timeout to the operator. Each operator here also
/// has a fatal no-frame deadline, but that deadline ends the run, so counting only its expiry would
/// report at most one timeout per run and never a stall the device recovers from. The rule below is
/// the non-fatal timeout every operator in this module uses instead, so the three report stalls on
/// the same terms. It is included only from operator sources and is not installed.

// clang-format off: see the note on the include block in v4l2_capture_op.hpp.
#include <algorithm>
#include <chrono>  // NOLINT(build/c++11)
#include <cstdint>
#include <mutex>
#include <optional>

#include <holoscan/core/errors.hpp>
#include <holoscan/core/expected.hpp>
#include <holoscan/core/sample.hpp>
#include <holoscan/sensor_io/diagnostics.hpp>
#include <holoscan/sensor_io/diagnostics_schema.hpp>
// clang-format on

namespace holoscan::camera::acquisition_health {

/// @brief Expected frame periods without a frame after which the source counts as stalled.
/// @note Three rather than one or two, because a single late frame or one dropped by the device is
/// already reported as a sequence gap, and a timeout should mean the stream stopped rather than
/// stuttered.
inline constexpr std::int64_t kStallFramePeriods = 3;

/// @brief Shortest stall timeout, whatever the frame rate.
/// @note Matches the readers' poll interval, below which a stall could not be observed anyway.
inline constexpr std::chrono::nanoseconds kMinimumStallTimeout = std::chrono::milliseconds{100};

/// @brief Longest period, in requested frame periods, that a source following its delivered rate
/// may be timed against.
/// @note Four covers exposure auto-priority taking 30 fps to 7.5. Without a bound, each longer gap
/// would lengthen the next timeout, so a camera slowing to a crawl or stopping would stop counting.
inline constexpr std::int64_t kMaximumFollowedFramePeriods = 4;

/// @brief Return the stall timeout for a frame period.
/// @param frame_period_ns Expected nanoseconds between consecutive frames.
[[nodiscard]] constexpr std::int64_t stall_timeout_ns(std::int64_t frame_period_ns) noexcept {
  return std::max(kStallFramePeriods * frame_period_ns, kMinimumStallTimeout.count());
}

/// @brief Return the stall timeout for a nominal frame rate.
/// @param fps Requested frames per second; must be positive.
[[nodiscard]] constexpr std::int64_t stall_timeout_ns_for_fps(double fps) noexcept {
  return stall_timeout_ns(static_cast<std::int64_t>(1e9 / fps));
}

/// @brief Count the expiries of a stall timeout between frames.
///
/// Each expiry is one call to \ref holoscan::sensor_io::HealthMonitor::record_timeout, so a stall
/// that spans three timeouts counts three. Nothing is counted before the first frame of a stream,
/// because the wait for a device to begin producing is bring-up rather than a stall, and a sensor
/// that takes seconds to start would otherwise report a burst of timeouts on every run.
///
/// Timestamps are plain nanoseconds in one domain chosen by the caller, so a reader thread can
/// pass its own monotonic clock and an operator that only sees frames can pass the device's.
/// The object is not thread-safe and allocates nothing.
class StallTimer {
 public:
  /// @brief Construct a timer with a fixed timeout.
  /// @param timeout_ns Stall timeout in nanoseconds; zero leaves the timer disarmed until
  /// \ref set_timeout is called.
  explicit constexpr StallTimer(std::int64_t timeout_ns = 0) noexcept : timeout_ns_(timeout_ns) {}

  /// @brief Change the timeout, for a source that learns its frame period while streaming.
  /// @note Expiries already counted for the current stall stay counted.
  constexpr void set_timeout(std::int64_t timeout_ns) noexcept { timeout_ns_ = timeout_ns; }

  /// @brief Return the timeout in nanoseconds.
  [[nodiscard]] constexpr std::int64_t timeout_ns() const noexcept { return timeout_ns_; }

  /// @brief Return the expiries not yet counted for the stall that has lasted until \p now_ns.
  /// @param now_ns Current time in the caller's domain.
  /// @return Zero before the first frame, while the timeout is disarmed, and while the current
  /// interval is shorter than the timeout; otherwise the expiries reached since the last call.
  [[nodiscard]] constexpr std::uint64_t expired(std::int64_t now_ns) noexcept {
    if (!has_frame_ || timeout_ns_ <= 0 || now_ns <= last_frame_ns_) return 0U;
    const auto total = static_cast<std::uint64_t>((now_ns - last_frame_ns_) / timeout_ns_);
    const std::uint64_t fresh = total > counted_ ? total - counted_ : 0U;
    counted_ = std::max(counted_, total);
    return fresh;
  }

  /// @brief Record that a frame arrived at \p now_ns, ending any stall.
  /// @return Expiries the ended interval reached that no call to \ref expired counted. A frame can
  /// arrive after a timeout boundary that no empty wait reported, and that expiry is still a stall.
  [[nodiscard]] constexpr std::uint64_t arrived(std::int64_t now_ns) noexcept {
    const std::uint64_t uncounted = expired(now_ns);
    last_frame_ns_ = now_ns;
    has_frame_ = true;
    counted_ = 0U;
    return uncounted;
  }

  /// @brief Record a frame, then time the next interval from the rate the source is running at.
  /// @param now_ns Arrival time in the caller's domain.
  /// @param requested_period_ns Requested frame period, below which the timeout never falls.
  /// @return As \ref arrived.
  /// @note For a source that may slow below its requested rate, such as a UVC camera extending its
  /// exposure in low light. The next timeout is three of the interval this frame ended, held
  /// between the requested period and \ref kMaximumFollowedFramePeriods of it, so a camera that
  /// settles at a lower rate counts an expiry only when a gap reaches the bounded timeout.
  /// At a requested 30 fps the upper bound on this timeout is about 400 ms.
  [[nodiscard]] constexpr std::uint64_t arrived_following_rate(
      std::int64_t now_ns, std::int64_t requested_period_ns) noexcept {
    const std::int64_t interval =
        has_frame_ && now_ns > last_frame_ns_ ? now_ns - last_frame_ns_ : 0;
    const std::uint64_t uncounted = arrived(now_ns);
    timeout_ns_ = stall_timeout_ns(std::clamp(interval, requested_period_ns,
                                              kMaximumFollowedFramePeriods * requested_period_ns));
    return uncounted;
  }

  /// @brief Forget the previous frame, so the next stream's bring-up is not counted as a stall.
  constexpr void reset() noexcept {
    has_frame_ = false;
    counted_ = 0U;
  }

 private:
  std::int64_t timeout_ns_{};
  std::int64_t last_frame_ns_{};
  std::uint64_t counted_{};
  bool has_frame_{};
};

/// @brief Measure only device-poll time and confirm arrivals only after a successful dequeue.
/// @note Scheduler backpressure and empty readable notifications provide no camera timing evidence.
class PollStallTimer {
 public:
  explicit constexpr PollStallTimer(std::int64_t requested_period_ns) noexcept
      : requested_period_ns_(requested_period_ns), stall_(stall_timeout_ns(requested_period_ns)) {}

  [[nodiscard]] constexpr std::uint64_t waited(std::int64_t duration_ns) noexcept {
    elapsed_ns_ += std::max<std::int64_t>(duration_ns, 0);
    return stall_.expired(elapsed_ns_);
  }

  void acquired() noexcept {
    static_cast<void>(stall_.arrived_following_rate(elapsed_ns_, requested_period_ns_));
  }

 private:
  std::int64_t requested_period_ns_;
  std::int64_t elapsed_ns_{};
  StallTimer stall_;
};

/// @brief Track the shortest interval between consecutive frames as a source's frame period.
/// @note For a source configured from a file this operator does not read, so the requested rate is
/// unknown. The shortest interval is used rather than a mean because every stall and every dropped
/// frame lengthens an interval while nothing shortens one below the true period by more than the
/// arrival jitter, which the stall factor absorbs.
class FramePeriodEstimate {
 public:
  /// @brief Record a frame at \p timestamp_ns and return the current estimate, if any.
  [[nodiscard]] constexpr std::optional<std::int64_t> observe(std::int64_t timestamp_ns) noexcept {
    if (previous_ns_ && timestamp_ns > *previous_ns_) {
      const std::int64_t interval = timestamp_ns - *previous_ns_;
      shortest_ns_ = shortest_ns_ ? std::min(*shortest_ns_, interval) : interval;
    }
    previous_ns_ = timestamp_ns;
    return shortest_ns_;
  }

  /// @brief Forget the stream, because a restarted source may run at a different rate.
  constexpr void reset() noexcept {
    previous_ns_.reset();
    shortest_ns_.reset();
  }

  /// @brief Break timestamp continuity without discarding the learned frame period.
  constexpr void break_interval() noexcept { previous_ns_.reset(); }

 private:
  std::optional<std::int64_t> previous_ns_{};
  std::optional<std::int64_t> shortest_ns_{};
};

/// @brief Return the publication options that correlate a health record with its sample.
[[nodiscard]] inline holoscan::EmitOptions emit_options(
    const holoscan::sensor_io::AcquisitionHealth& health) noexcept {
  holoscan::EmitOptions options{};
  if (health.frame_id != 0U) {
    options.frame_id = health.frame_id;
  }
  if (health.capture_time.valid()) {
    options.capture_time = health.capture_time;
  }
  return options;
}

/// @brief Publish the monitor's record on \p port when it has changed.
/// @param port Output typed `holoscan::schema::AcquisitionHealthT`.
/// @param monitor The source's accumulator.
/// @return Success when nothing was due or the record was accepted; otherwise the emit error.
/// @note A pre-submit rejection leaves the snapshot due. Success or a terminal post-submit
/// outcome consumes it; a later anomaly produces a fresh cumulative snapshot.
/// Callers do not fail an activation over this result: the health port is a droppable second edge,
/// and a full or unsubscribed diagnostics queue is no reason to stop delivering frames.
template <typename HealthOutput>
[[nodiscard]] holoscan::expected<void, holoscan::Error> publish_if_changed(
    HealthOutput& port, holoscan::sensor_io::HealthMonitor& monitor) {
  if (!monitor.changed()) {
    return {};
  }
  const holoscan::sensor_io::AcquisitionHealth& current = monitor.health();
  auto emitted = port.emit(holoscan::sensor_io::to_schema(current), emit_options(current));
  if (emitted || holoscan::publication_error_consumes_authority(emitted.error().code)) {
    static_cast<void>(monitor.publish());
  }
  return emitted;
}

/// @brief Do not consume the initial health snapshot on a wake without any acquired frame.
template <typename HealthOutput>
[[nodiscard]] holoscan::expected<void, holoscan::Error> publish_if_acquired(
    HealthOutput& port, holoscan::sensor_io::HealthMonitor& monitor,
    const holoscan::sensor_io::SequenceTracker& sequence) {
  if (!sequence.seen()) return {};
  return publish_if_changed(port, monitor);
}

/// @brief Snapshot a worker-shared monitor under its mutex, then emit without blocking the worker.
/// @param retry Compute-owned flag retaining pre-submit rejections until the next activation.
/// @note Worker updates after the snapshot remain due, even when this emit succeeds.
template <typename HealthOutput>
[[nodiscard]] holoscan::expected<void, holoscan::Error> publish_if_changed(
    HealthOutput& port, holoscan::sensor_io::HealthMonitor& monitor, std::mutex& mutex, bool& retry) {
  holoscan::sensor_io::AcquisitionHealth snapshot;
  {
    std::lock_guard lock(mutex);
    if (!retry && !monitor.changed()) return {};
    snapshot = monitor.publish();
  }
  auto emitted = port.emit(holoscan::sensor_io::to_schema(snapshot), emit_options(snapshot));
  retry = !emitted && !holoscan::publication_error_consumes_authority(emitted.error().code);
  return emitted;
}

/// @brief Return the current reading of `std::chrono::steady_clock` in nanoseconds.
[[nodiscard]] inline std::int64_t steady_now_ns() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace holoscan::camera::acquisition_health
