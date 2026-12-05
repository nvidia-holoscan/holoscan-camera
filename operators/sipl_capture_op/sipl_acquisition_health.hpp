// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <optional>

#include "acquisition_health/acquisition_health.hpp"

namespace holoscan::camera {

/// @brief Acquisition accounting independent of the SIPL/BSP buffer representation.
struct SIPLAcquisitionHealth {
  holoscan::sensor_io::SequenceTracker sequence;
  holoscan::sensor_io::HealthMonitor monitor;
  acquisition_health::FramePeriodEstimate period;
  acquisition_health::StallTimer stall;
  std::optional<std::int64_t> previous_capture_ns;
  bool streamed{};

  [[nodiscard]] holoscan::sensor_io::SequenceObservation observe(
      std::uint64_t id, bool device_sequence_valid, std::int64_t capture_ns) noexcept {
    if (!device_sequence_valid) sequence.reset();
    const auto observation = device_sequence_valid
        ? sequence.observe(id)
        : holoscan::sensor_io::SequenceObservation{.sequence = id, .first = true};
    const bool consecutive = device_sequence_valid && !observation.first &&
                             observation.gap == 0U && !observation.regressed;
    // Zero, repeated, or backwards timestamps cannot bound a camera stall. Do not use the
    // unusable reading as the next boundary, and preserve the learned period and total counts.
    if (capture_ns <= 0 || (previous_capture_ns && capture_ns <= *previous_capture_ns)) {
      stall.reset();
      period.break_interval();
      previous_capture_ns.reset();
      return observation;
    }
    // The service may replace unread buffers while the camera keeps running. A sequence gap,
    // or absent device sequence evidence, cannot establish that the camera stopped.
    if (!consecutive) {
      stall.reset();
      period.break_interval();
    }
    if (const auto frame_period = period.observe(capture_ns)) {
      stall.set_timeout(acquisition_health::stall_timeout_ns(*frame_period));
    }
    previous_capture_ns = capture_ns;
    for (auto expired = stall.arrived(capture_ns); expired != 0U; --expired) {
      monitor.record_timeout();
    }
    return observation;
  }

  void start() noexcept {
    sequence.reset();
    period.reset();
    stall.reset();
    previous_capture_ns.reset();
    if (streamed) monitor.restart();
    streamed = true;
  }
};

}  // namespace holoscan::camera
