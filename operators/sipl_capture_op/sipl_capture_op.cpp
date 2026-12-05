// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#include "sipl_capture_op/sipl_capture_op.hpp"

#include <dlpack/dlpack.h>

#include <algorithm>
#include <array>
#include <ctime>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

#include <holoscan/core/payload_options.hpp>
#include <holoscan/core/tensor_output_loan.hpp>

#include <holoscan/logger/logger.hpp>
#include <holoscan/sensor_io/image_metadata.hpp>

#include "acquisition_health/acquisition_health.hpp"
#include "sipl_capture_op/sipl_acquisition_health.hpp"
#include "sipl_capture_op/hsb_frame_metadata.hpp"
#include "sipl_capture_op/packed_yuv422_layout.hpp"
#include "sipl_capture_op/sipl_capture_service.hpp"
#include "sipl_capture_op/sipl_frame_output.hpp"
#include "sipl_capture_op/tsc_to_ns.hpp"

namespace holoscan::camera {

namespace {

// ---------------------------------------------------------------------------
// ARM Generic Timer helpers
// ---------------------------------------------------------------------------

// Read the ARM Generic Timer counter frequency register.  On Tegra/IGX Orin
// this register always reads 31,250,000 Hz and is accessible from EL0.
std::uint64_t read_arm_cntfrq() noexcept {
#if defined(__aarch64__)
  std::uint64_t cntfrq{};
  asm volatile("mrs %0, cntfrq_el0" : "=r"(cntfrq));
  return cntfrq > 0U ? cntfrq : 31'250'000ULL;
#else
  return 31'250'000ULL;
#endif
}

// File-scope constant — computed once at load time.
const std::uint64_t kArmCntfrq = read_arm_cntfrq();

// Read current ARM virtual timer counter as nanoseconds (same domain as CLOCK_MONOTONIC).
std::optional<std::int64_t> arm_monotonic_now() noexcept {
#if defined(__aarch64__)
  std::uint64_t tsc{};
  asm volatile("mrs %0, cntvct_el0" : "=r"(tsc));
  if (tsc == 0U) {
    return std::nullopt;
  }
  return tsc_to_ns(tsc, kArmCntfrq);
#else
  return std::nullopt;
#endif
}

std::optional<std::int64_t> host_realtime_now() noexcept {
  timespec now{};
  if (clock_gettime(CLOCK_REALTIME, &now) != 0) return std::nullopt;
  return static_cast<std::int64_t>(now.tv_sec) *
             static_cast<std::int64_t>(kNanosecondsPerSecond) + now.tv_nsec;
}

// Why a frame's HSB timestamp can't be used, for SIPLCaptureOp's diagnostics.
std::string unusable_hsb_timestamp_reason(const std::optional<HsbFrameMetadata>& record,
                                          std::optional<std::int64_t> realtime_ns) {
  if (!record) return "no HSB record";
  const auto timestamp = hsb_timestamp_ns(*record);
  if (!timestamp) return "invalid HSB timestamp";
  if (!realtime_ns) return "host time unavailable";
  const std::int64_t offset_ms = (*timestamp - *realtime_ns) / 1'000'000;
  return "HSB time is " + std::to_string(offset_ms < 0 ? -offset_ms : offset_ms) + " ms " +
         (offset_ms < 0 ? "behind" : "ahead of") + " host time";
}

// ---------------------------------------------------------------------------
// Frame guard
// ---------------------------------------------------------------------------

// RAII guard: releases the SIPL frame on destruction unless handoff_pending_output() was called.
class AcquiredFrameGuard {
 public:
  AcquiredFrameGuard(SIPLCaptureService& service, SIPLCaptureService::AcquiredFrame& frame)
      : service_(service), frame_(frame) {}

  ~AcquiredFrameGuard() {
    if (active_) {
      service_.release_acquired_frame(frame_);
    }
  }

  // Transfer SIPL buffer ownership to the pending-release map so it stays alive until the
  // downstream consumer frees the Tensor.  After this call the SIPL buffer must NOT be
  // released by this guard.
  void handoff_pending_output() {
    if (!active_) {
      return;
    }
    service_.release_raw_buffer_if_unused(frame_.buffer, frame_.buffer_raw);
    service_.register_pending_output(frame_.cuda_ptr, frame_.buffer);
    active_ = false;
  }

  // Release the SIPL buffer early (before compute() returns) so the capture pipeline can reuse
  // it immediately once the copy into the pool slot is complete.
  void release() {
    if (active_) {
      service_.release_acquired_frame(frame_);
      active_ = false;
    }
  }

 private:
  SIPLCaptureService& service_;
  SIPLCaptureService::AcquiredFrame& frame_;
  bool active_{ true };
};

// ---------------------------------------------------------------------------
// Sensor metadata conversion
// ---------------------------------------------------------------------------

// Converts the SIPL ImageMetaData struct (+ optional HSB board metadata) to
// SIPLFrameMetadataT (FlatBuffers native table).
// Called from compute() after reading both sources from the frame buffer.
SIPLFrameMetadataT make_sensor_metadata(const nvsipl::INvSIPLClient::ImageMetaData& m,
    const std::optional<HsbFrameMetadata>& hsb,
    const nvsipl::IspStatsInfo* isp_stats,
    std::int32_t width = 0,
    std::int32_t height = 0,
    std::uint32_t nv12_uv_stride = 0,
    std::uint64_t nv12_uv_offset = 0) {
  SIPLFrameMetadataT out{};
  out.frame_capture_start_tsc = m.frameCaptureStartTSC;
  out.frame_capture_end_tsc = m.frameCaptureTSC;

  // SIPL defines DEVBLK_CDI_MAX_EXPOSURES = 8; clamp defensively.
  const auto n = static_cast<std::uint8_t>(
      std::min(static_cast<std::uint32_t>(m.numExposures), 8U));
  out.num_exposures = n;

  // Exposure times and gains.
  out.exp_time_valid = m.sensorExpInfo.expTimeValid != 0;
  out.gain_valid     = m.sensorExpInfo.gainValid != 0;
  out.exposure_time.assign(m.sensorExpInfo.exposureTime,
                           m.sensorExpInfo.exposureTime + n);
  out.sensor_gain.assign(m.sensorExpInfo.sensorGain,
                         m.sensorExpInfo.sensorGain + n);

  // White-balance gains: one SIPLWbGain per exposure (R, Gr, Gb, B).
  out.wb_valid = m.sensorWBInfo.wbValid != 0;
  out.wb_gain.reserve(n);
  for (std::uint8_t i = 0; i < n; ++i) {
    const auto& g = m.sensorWBInfo.wbGain[i].value;
    out.wb_gain.push_back(SIPLWbGain(g[0], g[1], g[2], g[3]));
  }

  // Temperature.
  out.temp_valid = m.sensorTempInfo.tempValid != 0;
  const auto nt = std::min(static_cast<std::uint32_t>(m.sensorTempInfo.numTemperatures), 4U);
  out.sensor_temp_celsius.assign(m.sensorTempInfo.sensorTempCelsius,
                                 m.sensorTempInfo.sensorTempCelsius + nt);

  // Error flag and sensor-embedded timestamp.
  out.error_flag            = m.errorFlag;
  out.frame_timestamp_valid = m.frameTimestampInfo.frameTimestampValid != 0;
  out.frame_timestamp       = m.frameTimestampInfo.frameTimestamp;

  // ISP statistics blob (NV12 mode only; null pointer in RAW10 mode).
  if (isp_stats) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(isp_stats);
    out.isp_stats_blob.assign(bytes, bytes + sizeof(nvsipl::IspStatsInfo));
  }

  // NV12 UV plane geometry (zero in RAW10 mode; non-zero values from NvSci attributes).
  out.nv12_uv_stride = nv12_uv_stride;
  out.nv12_uv_offset = nv12_uv_offset;

  // Frame pixel dimensions (from SIPL buffer plane attributes).
  out.width  = width;
  out.height = height;

  // HSB board metadata (optional — only present on Hololink camera modules).
  if (hsb) {
    out.hsb_valid         = true;
    out.hsb_flags         = hsb->flags;
    out.hsb_psn           = hsb->psn;
    out.hsb_crc           = hsb->crc;
    out.hsb_frame_number  = hsb->frame_number;
    out.hsb_timestamp_s   = hsb->timestamp_s;
    out.hsb_timestamp_ns  = hsb->timestamp_ns;
    out.hsb_bytes_written = hsb->bytes_written;
    out.hsb_metadata_s    = hsb->metadata_s;
    out.hsb_metadata_ns   = hsb->metadata_ns;
  }

  return out;
}

}  // namespace

// Every acquired frame is observed here, unlike published_frames_, which sees only published ones
// so that a skipped frame degrades the next. That is what lets a skipped frame count as dropped
// rather than lost.
struct SIPLCaptureOp::HealthState : SIPLAcquisitionHealth {};

// ---------------------------------------------------------------------------
// Setup / contract
// ---------------------------------------------------------------------------

SIPLCaptureOp::SIPLCaptureOp(std::shared_ptr<SIPLCaptureService> service,
                             std::uint32_t camera_index, holoscan::MemoryKind memory_kind,
                             std::optional<holoscan::schema::ImageEncoding> frame_encoding)
    : service_(std::move(service)),
      camera_index_(camera_index),
      memory_kind_(memory_kind),
      frame_encoding_(frame_encoding),
      health_state_(std::make_unique<HealthState>()) {
  if (frame_encoding_ && !sipl_frame_encoding_supported(*frame_encoding_)) {
    throw std::invalid_argument("SIPLCaptureOp: frame_encoding must be NV12, CUSTOM, YUYV or UYVY");
  }
  if (!service_) {
    throw std::invalid_argument("SIPLCaptureOp: service must not be null");
  }
  if (memory_kind_ != holoscan::MemoryKind::kHost &&
      memory_kind_ != holoscan::MemoryKind::kPinnedHost &&
      memory_kind_ != holoscan::MemoryKind::kCudaDevice) {
    // kUnknown is a diagnostic value the schema never admits for a published tensor. kCudaManaged
    // is host-writable and would appear to work, but a captured frame that migrates on first
    // device touch trades a copy this operator can see for a fault it cannot, so it is refused
    // until some consumer asks for it and can say why.
    throw std::invalid_argument(
        "SIPLCaptureOp: memory_kind must be kHost, kPinnedHost, or kCudaDevice");
  }
}

SIPLCaptureOp::~SIPLCaptureOp() = default;

void SIPLCaptureOp::setup(holoscan::OperatorSpec& spec) {
  auto& output = spec.output(frame, "frame");
  output.max_emits_per_compute(1U).produces_tensor(
      sipl_frame_output_spec(memory_kind_, frame_encoding_));
  if (frame_encoding_) {
    output.produces_field(holoscan::schema::ImageFields::encoding, {*frame_encoding_});
  } else {
    output.produces_field(holoscan::schema::ImageFields::encoding,
                          std::span<const holoscan::schema::ImageEncoding>{kSiplFrameEncodings});
  }
  spec.output(sensor_data, "sensor_data").max_emits_per_compute(1U);
  spec.output(health, "health").max_emits_per_compute(1U);
  spec.notification_source(frame_ready_, "frame-ready").capacity(4U).sender_reference_capacity(1U);

  spec.lifecycle()
      .stage(holoscan::LifecycleStage::kConfigure, &SIPLCaptureOp::on_configure)
      .stage(holoscan::LifecycleStage::kDiscover,  &SIPLCaptureOp::on_discover)
      .stage(holoscan::LifecycleStage::kAllocate,  &SIPLCaptureOp::on_allocate)
      .stage(holoscan::LifecycleStage::kArm,       &SIPLCaptureOp::on_arm)
      .stage(holoscan::LifecycleStage::kStart,     &SIPLCaptureOp::on_start)
      .stage(holoscan::LifecycleStage::kStop,      &SIPLCaptureOp::on_stop)
      .stage(holoscan::LifecycleStage::kRelease,   &SIPLCaptureOp::on_release);
}

holoscan::Contract SIPLCaptureOp::contract() const {
  holoscan::Contract result;
  result.trigger(holoscan::OnNotified{ .event = frame_ready_ });
  return result;
}

// ---------------------------------------------------------------------------
// Lifecycle hooks
// ---------------------------------------------------------------------------

LifecycleStatus SIPLCaptureOp::on_configure(LifecycleContext& /*ctx*/) noexcept {
  return guards_.run<LifecycleStage::kConfigure>([this]() noexcept -> LifecycleStatus {
    timeout_us_ = service_->default_timeout_us();
    frame_count_ = 0;
    // Reset the clock discipline so it re-primes in the next lifecycle generation.
    clock_discipline_.bind(holoscan::ClockId{});
    return LifecycleStatus::kOk;
  });
}

LifecycleStatus SIPLCaptureOp::on_discover(LifecycleContext& /*ctx*/) noexcept {
  return guards_.run<LifecycleStage::kDiscover>([this]() noexcept -> LifecycleStatus {
    std::uint32_t count = 0;
    try {
      count = service_->camera_count();
    } catch (const std::exception& e) {
      HOLOSCAN_LOG_ERROR("SIPLCaptureOp: camera_count failed: {}", e.what());
      return LifecycleStatus::kFatalFailure;
    }
    if (camera_index_ >= count) {
      HOLOSCAN_LOG_ERROR("SIPLCaptureOp: camera_index {} out of range ({} cameras)",
          camera_index_, count);
      return LifecycleStatus::kFatalFailure;
    }
    try {
      const auto info = service_->camera_info_snapshot().at(camera_index_);
      const auto encoding = sipl_frame_encoding(info.pixel_format, service_->raw_output());
      if (frame_encoding_ && encoding != *frame_encoding_) {
        HOLOSCAN_LOG_ERROR(
            "SIPLCaptureOp: camera {} discovered encoding {} disagrees with frame_encoding {}",
            camera_index_, holoscan::schema::EnumNameImageEncoding(encoding),
            holoscan::schema::EnumNameImageEncoding(*frame_encoding_));
        return LifecycleStatus::kFatalFailure;
      }
      embedded_top_lines_ = info.embedded_top_lines;
      raw_image_offset_ = info.offset;
      raw_image_height_ = info.height;
      hsb_timestamps_ = service_->uses_hsb_transport(camera_index_);
    } catch (const std::exception& e) {
      HOLOSCAN_LOG_ERROR("SIPLCaptureOp: get_camera_info failed: {}", e.what());
      return LifecycleStatus::kFatalFailure;
    }
    return LifecycleStatus::kOk;
  });
}

LifecycleStatus SIPLCaptureOp::on_allocate(LifecycleContext& /*ctx*/) noexcept {
  // NvSci buffer allocation happens lazily inside start_buffers() (called from
  // add_operator_ref()), so there is nothing to do here for individual operators.
  // Returning kSkipped lets the guard record that we are allocation-ready without
  // claiming ownership of anything to release.
  return guards_.run<LifecycleStage::kAllocate>(
      []() noexcept -> LifecycleStatus { return LifecycleStatus::kSkipped; });
}

LifecycleStatus SIPLCaptureOp::on_arm(LifecycleContext& ctx) noexcept {
  return guards_.run<LifecycleStage::kArm>([this, &ctx]() noexcept -> LifecycleStatus {
    // Re-arming must release the old generation's sender before claiming the single sender slot.
    sender_ = {};
    auto sender = ctx.notification_sender(frame_ready_);
    if (!sender) {
      HOLOSCAN_LOG_ERROR("SIPLCaptureOp: failed to get notification sender: {}",
          sender.error().message);
      return LifecycleStatus::kFatalFailure;
    }
    sender_ = std::move(*sender);
    return LifecycleStatus::kOk;
  });
}

LifecycleStatus SIPLCaptureOp::on_start(LifecycleContext& /*ctx*/) noexcept {
  return guards_.run<LifecycleStage::kStart>([this]() noexcept -> LifecycleStatus {
    // published_frames_ belongs here: SIPL resets the pipeline frame sequence on every start,
    // and kStart is the minimal suffix Core replays on a kStop+kStart restart (kArm is skipped).
    // Resetting here guarantees the tracker is fresh after every restart without relying on kArm.
    published_frames_.reset();
    // Same reasoning: the health counts follow SIPL's per-start sequence, so each start after the
    // first begins a new epoch.
    health_state_->start();
    hsb_gate_.reset();
    // kStop/kStart restarts can reset HSB to board-relative time without kRelease.
    clock_discipline_.bind(holoscan::ClockId{});
    bool acquired_ref = false;
    try {
      // Hold a service reference before registering: a restart rebuilds camera state here.
      service_->add_operator_ref();
      acquired_ref = true;
      service_->set_frame_ready_callback(camera_index_, [this]() {
        if (auto result = sender_.post(); !result) {
          const auto code = result.error().code;
          if (code != holoscan::ErrorCode::kBackpressured
              && code != holoscan::ErrorCode::kNotReady
              && code != holoscan::ErrorCode::kClosed
              && code != holoscan::ErrorCode::kStaleEndpoint) {
            HOLOSCAN_LOG_WARN("SIPLCaptureOp: notification post failed: {}", result.error().message);
          }
        }
      });
    } catch (const std::exception& e) {
      service_->set_frame_ready_callback(camera_index_, {});
      if (acquired_ref) {
        try {
          service_->remove_operator_ref();
        } catch (const std::exception& cleanup_error) {
          HOLOSCAN_LOG_ERROR("SIPLCaptureOp: start cleanup failed: {}", cleanup_error.what());
        }
      }
      HOLOSCAN_LOG_ERROR("SIPLCaptureOp: start failed: {}", e.what());
      return LifecycleStatus::kFatalFailure;
    }
    return LifecycleStatus::kOk;
  });
}

LifecycleStatus SIPLCaptureOp::on_stop(LifecycleContext& /*ctx*/) noexcept {
  return guards_.run<LifecycleStage::kStop>([this]() noexcept -> LifecycleStatus {
    service_->set_frame_ready_callback(camera_index_, {});
    try {
      service_->remove_operator_ref();
    } catch (const std::exception& e) {
      HOLOSCAN_LOG_ERROR("SIPLCaptureOp: remove_operator_ref failed: {}", e.what());
      return LifecycleStatus::kFatalFailure;
    }
    return LifecycleStatus::kOk;
  });
}

LifecycleStatus SIPLCaptureOp::on_release(LifecycleContext& /*ctx*/) noexcept {
  // Not routed through guards_.run<kRelease>: that gates on kAllocate having reported kOk, but
  // NvSci allocation lives in the shared, ref-counted SIPLCaptureService, so on_allocate always
  // reports kSkipped and guards_.allocated() is never true -- gating on it here withheld this
  // body on every release, not just the early-bring-up-failure case the guard exists for.
  // sender_ and clock_discipline_ are the kArm- and compute()-scoped state actually owned here,
  // and both lines are idempotent, so running them unconditionally is correct whether or not
  // kArm/kStart ever succeeded.
  sender_ = {};
  // The measured offset between SIPL TSC and the reference clock is valid for
  // exactly one SIPL pipeline session. Clear it so the next generation re-primes rather than
  // projecting through a stale offset from a previous session.
  clock_discipline_.bind(holoscan::ClockId{});
  return LifecycleStatus::kOk;
}

// ---------------------------------------------------------------------------
// Clock settlement
// ---------------------------------------------------------------------------

void SIPLCaptureOp::ensure_clock_settled(holoscan::ExecutionContext& context) noexcept {
  if (clock_discipline_.settled()) {
    return;
  }
  const holoscan::ClockRef reference = context.clock();
  if (!reference.id().valid()) {
    return;
  }
  // HSB is synchronized externally to host CLOCK_REALTIME (-O 0 PTP setup).
  // Native SIPL capture ticks instead share the ARM Generic Timer counter.
  // Measure the selected clock's offset to the graph, never from frame arrival.
  clock_discipline_.bind(reference);
  (void)clock_discipline_.prime(
      [this]() noexcept -> std::optional<std::int64_t> {
        return hsb_timestamps_ ? host_realtime_now() : arm_monotonic_now();
      },
      [&reference]() noexcept -> std::optional<std::int64_t> {
        const auto now = reference.now();
        if (!now) {
          return std::nullopt;
        }
        return now->timestamp_ns;
      });
}

// ---------------------------------------------------------------------------
// compute()
// ---------------------------------------------------------------------------

holoscan::expected<void, holoscan::Error> SIPLCaptureOp::compute(
    holoscan::ExecutionContext& context) {
  // Acquire one frame from the service (blocks until a frame is available or times out).
  SIPLCaptureService::AcquiredFrame acquired;
  try {
    acquired = service_->acquire_frame(camera_index_, timeout_us_);
  } catch (const std::exception& e) {
    return holoscan::make_unexpected(
        holoscan::Error{ holoscan::ErrorCode::kFailure, e.what() });
  }
  if (acquired.status != SIPLCaptureService::AcquireStatus::kOk) {
    return holoscan::make_unexpected(
        holoscan::Error{ holoscan::ErrorCode::kFailure, "SIPL acquire_frame reported failure" });
  }

  AcquiredFrameGuard frame_guard(*service_, acquired);

  auto* nvm_buf = dynamic_cast<nvsipl::INvSIPLClient::INvSIPLNvMBuffer*>(acquired.buffer);
  const auto img_meta = nvm_buf->GetImageData();

  // Prefer the sensor-reported frame sequence number for gap detection; fall back to a local
  // counter when the driver does not populate the embedded sequence field.
  const std::uint64_t local_seq = ++frame_count_;
  const std::uint64_t seq =
      img_meta.frameSeqNumInfo.frameSeqNumValid
          ? img_meta.frameSeqNumInfo.frameSequenceNumber
          : local_seq;
  HealthState& health_state = *health_state_;
  // The fallback ID correlates payloads only; loss and stall inference require device evidence.
  const auto health_observation = health_state.observe(
      seq, img_meta.frameSeqNumInfo.frameSeqNumValid,
      tsc_to_ns(img_meta.frameCaptureTSC, kArmCntfrq));
  // Diagnostics never fail an activation; see acquisition_health::publish_if_changed.
  const auto publish_health = [this, &health_state]() {
    static_cast<void>(acquisition_health::publish_if_changed(health, health_state.monitor));
  };

  // HSDK Image::header means exposure start. HSB first-data time instead marks
  // data reaching the FPGA, before host reception. It is not a calibrated
  // optical exposure start/end/midpoint. Both header and envelope use it so
  // scheduling does not rely on the skewed Tegra receive timestamps.
  // Supported non-HSB cameras retain their native capture-end timestamp.
  std::optional<std::int64_t> source_timestamp;
  if (hsb_timestamps_) {
    const auto realtime = host_realtime_now();
    if (realtime && acquired.hsb_metadata) {
      source_timestamp = hsb_timestamp_in_host_epoch(*acquired.hsb_metadata, *realtime);
    }
    const auto skipped_before = hsb_gate_.skipped();
    switch (hsb_gate_.on_frame(source_timestamp.has_value(), std::chrono::steady_clock::now())) {
      case HsbTimestampGate::Decision::kUse:
        if (skipped_before > 0U && clock_discipline_.settled()) {
          HOLOSCAN_LOG_INFO("SIPLCaptureOp: usable HSB timestamps again after {} skipped frames",
                            skipped_before);
        }
        break;
      case HsbTimestampGate::Decision::kSkip: {
        const auto skipped = hsb_gate_.skipped();
        if (!clock_discipline_.settled()) {
          if (skipped == 1U) {
            HOLOSCAN_LOG_INFO("SIPLCaptureOp: waiting for HSB timestamps synchronized to host time");
          }
        } else if ((skipped & (skipped - 1U)) == 0U) {
          HOLOSCAN_LOG_WARN("SIPLCaptureOp: skipping a frame without a usable HSB timestamp ({}); {} "
                            "in a row",
                            unusable_hsb_timestamp_reason(acquired.hsb_metadata, realtime),
                            skipped);
        }
        health_state.monitor.record_drop(health_observation);
        publish_health();
        return {};
      }
      case HsbTimestampGate::Decision::kFail:
        return holoscan::make_unexpected(holoscan::Error{
            holoscan::ErrorCode::kFailure,
            "SIPLCaptureOp: no usable HSB timestamp for " +
                std::to_string(HsbTimestampGate::kWait.count()) + " s (" +
                unusable_hsb_timestamp_reason(acquired.hsb_metadata, realtime) +
                "); check PTP setup"});
    }
  } else if (img_meta.frameCaptureTSC != 0U) {
    source_timestamp = tsc_to_ns(img_meta.frameCaptureTSC, kArmCntfrq);
  } else {
    return holoscan::make_unexpected(holoscan::Error{
        holoscan::ErrorCode::kFailure, "SIPLCaptureOp: frame capture end timestamp is unavailable"});
  }
  // Primed at the first usable frame rather than in a lifecycle stage, although any forward stage
  // could resolve the clock: the HSB gate above reads settled() as "a usable frame has arrived this
  // stream", so priming at kStart would report the initial PTP wait as skipped frames.
  ensure_clock_settled(context);
  const auto capture_time = clock_discipline_.project(*source_timestamp);
  if (!capture_time) {
    return holoscan::make_unexpected(holoscan::Error{
        holoscan::ErrorCode::kFailure, "SIPLCaptureOp: cannot project capture timestamp"});
  }
  holoscan::EmitOptions options{};
  options.frame_id = seq;
  options.capture_time = *capture_time;
  if (img_meta.errorFlag) {
    options.flags |= holoscan::SampleFlags::kInvalid;
  }

  // Detect ISP NV12, direct RAW Bayer, or direct packed YUV422 capture.
  const bool is_nv12 = (acquired.plane_count >= 2U) &&
                       (acquired.plane_color_format[0] == NvSciColor_Y8) &&
                       (acquired.plane_color_format[1] == NvSciColor_V8U8);
  const bool is_raw10 =
      (acquired.plane_color_format[0] == NvSciColor_X2Rc10Rb10Ra10_Bayer10RGGB) ||
      (acquired.plane_color_format[0] == NvSciColor_X2Rc10Rb10Ra10_Bayer10BGGR) ||
      (acquired.plane_color_format[0] == NvSciColor_X2Rc10Rb10Ra10_Bayer10GRBG) ||
      (acquired.plane_color_format[0] == NvSciColor_X2Rc10Rb10Ra10_Bayer10GBRG);
  const bool is_uyvy = acquired.plane_count == 1U &&
                       acquired.plane_color_format[0] == NvSciColor_U8Y8V8Y8;
  const bool is_yuyv = acquired.plane_count == 1U &&
                       acquired.plane_color_format[0] == NvSciColor_Y8U8Y8V8;
  const bool is_yuv422 = is_uyvy || is_yuyv;

  if (!is_nv12 && !is_raw10 && !is_yuv422) {
    return holoscan::make_unexpected(holoscan::Error{
        holoscan::ErrorCode::kFailure,
        "SIPLCaptureOp: unsupported buffer color format"});
  }

  // NvSci allocation height can include padding and embedded data. Publish the sensor's
  // configured active height rather than deriving it from that allocation.
  const std::int64_t raw10_active_height = is_raw10
      ? static_cast<std::int64_t>(raw_image_height_)
      : 0;
  if (is_raw10 && raw10_active_height <= 0) {
    return holoscan::make_unexpected(holoscan::Error{
        holoscan::ErrorCode::kFailure,
        "SIPLCaptureOp: RAW image height must be positive"});
  }

  // For NV12 the consumer needs both Y and UV planes; wrap the full buffer.
  // For RAW10 wrap only the active rows (pitch × active height); the embedded rows are skipped
  // at the copy source below rather than published. Packed YUV excludes the final row's padding
  // so the copy fits the exact addressed span of the strided Tensor loan.
  std::optional<PackedYuv422Layout> packed_layout;
  if (is_yuv422) {
    try {
      packed_layout = packed_yuv422_layout(acquired.plane_width[0], acquired.plane_height[0],
                                           acquired.plane_pitch[0]);
    } catch (const std::invalid_argument& error) {
      return holoscan::make_unexpected(
          holoscan::Error{holoscan::ErrorCode::kInvalidArgument, error.what()});
    }
  }
  // Bound RAW10's pitch * active_height before multiplying so the byte span cannot overflow.
  if (is_raw10 && acquired.plane_pitch[0] >
                      kSiplMaxFrameBytes / static_cast<std::uint64_t>(raw10_active_height)) {
    return holoscan::make_unexpected(
        holoscan::Error{holoscan::ErrorCode::kInvalidArgument,
                        "SIPLCaptureOp: frame exceeds the 64 MiB output contract"});
  }
  const std::int64_t tensor_bytes = packed_layout
      ? packed_layout->byte_span
      : is_nv12 ? static_cast<std::int64_t>(acquired.buffer_size)
                : static_cast<std::int64_t>(acquired.plane_pitch[0]) * raw10_active_height;

  if (tensor_bytes <= 0 || static_cast<std::uint64_t>(tensor_bytes) > kSiplMaxFrameBytes) {
    return holoscan::make_unexpected(
        holoscan::Error{holoscan::ErrorCode::kInvalidArgument,
                        "SIPLCaptureOp: frame exceeds the 64 MiB output contract"});
  }

  // Read all metadata that requires the SIPL buffer's CPU mapping BEFORE the tensor copy,
  // so the buffer can be released as soon as the copy is done.

  // RAW10 uses a CPU mapping as the copy source; HSB metadata was already copied by the worker.
  const void* raw_cpu_ptr = nullptr;
  if (is_raw10 && acquired.buf_obj != nullptr) {
    NvSciBufObjGetConstCpuPtr(acquired.buf_obj, &raw_cpu_ptr);
  }

  // The worker copied this record before releasing RAW and matched it to this ISP frame.
  const auto hsb_meta = acquired.hsb_metadata;

  // ISP statistics must be read before the buffer is released.
  const nvsipl::IspStatsInfo* isp_stats_ptr = nullptr;
  nvsipl::IspStatsInfo isp_stats_copy{};
  if (is_nv12) {
    auto* isp_if = service_->isp_stats(camera_index_);
    if (isp_if && nvm_buf) {
      const auto* info = isp_if->GetIspStatsInfo(nvm_buf);
      if (info) {
        isp_stats_copy = *info;
        isp_stats_ptr = &isp_stats_copy;
      }
    }
  }

  // Capture descriptor fields from acquired.* before the buffer is released.
  // acquired.plane_pitch/width/height/offset/color_format are pointers into SIPL buffer
  // attributes and expire when the buffer is returned to the capture pipeline.
  const auto desc_width        = static_cast<std::int32_t>(acquired.plane_width[0]);
  const auto desc_height       = is_raw10
      ? static_cast<std::int32_t>(raw10_active_height)
      : static_cast<std::int32_t>(acquired.plane_height[0]);
  const auto desc_y_pitch      = acquired.plane_pitch[0];
  const auto nv12_uv_pitch     = is_nv12 ? acquired.plane_pitch[1]  : 0U;
  const auto nv12_uv_offset    = is_nv12 ? acquired.plane_offset[1] : 0ULL;

  // NV12 (ISP output) is exactly what ImageEncoding_NV12 describes: one byte per luma/chroma
  // sample, addressed by plane_layouts below. RAW10 is NvSci's X2Rc10Rb10Ra10 packing -- three
  // 10-bit samples packed LSB-first into each 4-byte dword -- which no BAYER_* encoding describes:
  // the schema defines a Bayer sample's width as coming from the Tensor element type, i.e. one
  // Tensor element is one sample, and a packed dword is not byte-addressable per pixel. Declaring
  // BAYER_RGGB here would assert a container the bytes do not have and mislead any consumer that
  // demosaics from the descriptor alone. CUSTOM is the honest choice: it states no organization,
  // and the Bayer phase itself is already available out-of-band from
  // SIPLCaptureService::CameraInfo::bayer_format, which every consumer of this rig already reads
  // to configure capture.
  const holoscan::schema::ImageEncoding desc_encoding = is_nv12
      ? holoscan::schema::ImageEncoding_NV12
      : is_yuyv ? holoscan::schema::ImageEncoding_YUYV
      : is_uyvy ? holoscan::schema::ImageEncoding_UYVY
                : holoscan::schema::ImageEncoding_CUSTOM;

  if (frame_encoding_ && desc_encoding != *frame_encoding_) {
    return holoscan::make_unexpected(
        holoscan::Error{holoscan::ErrorCode::kInvalidArgument,
                        std::format("SIPLCaptureOp: camera {} captured encoding {} disagrees with "
                                    "frame_encoding {}",
                                    camera_index_,
                                    holoscan::schema::EnumNameImageEncoding(desc_encoding),
                                    holoscan::schema::EnumNameImageEncoding(*frame_encoding_))});
  }

  // Single-exposure sensor values; zero when the sensor does not report them.
  const std::int64_t desc_exposure_ns =
      (img_meta.sensorExpInfo.expTimeValid != 0 && img_meta.numExposures >= 1U)
          ? static_cast<std::int64_t>(img_meta.sensorExpInfo.exposureTime[0] *
                                      static_cast<double>(kNanosecondsPerSecond))
          : 0;
  const float desc_gain =
      (img_meta.sensorExpInfo.gainValid != 0 && img_meta.numExposures >= 1U)
          ? img_meta.sensorExpInfo.sensorGain[0]
          : 0.0f;

  // Copy the SIPL buffer into a pool-allocated tensor at the placement the compiled plan froze.
  static constexpr DLDataType kUInt8 = holoscan::dtype::kUInt8;
  const std::array<int64_t, 1> loan_shape{ tensor_bytes };

  const holoscan::TensorLoanRequest request = packed_layout
      ? holoscan::TensorLoanRequest{.shape = packed_layout->shape, .dtype = kUInt8,
                                    .byte_strides =
                                        std::span<const std::int64_t>{packed_layout->byte_strides}}
      : holoscan::TensorLoanRequest{.shape = loan_shape, .dtype = kUInt8};
  auto loan = frame.allocate_tensor(request);
  if (!loan) {
    const auto code = loan.error().code;
    if (code == holoscan::ErrorCode::kResourceExhausted) {
      HOLOSCAN_LOG_WARN("SIPLCaptureOp: tensor pool exhausted; dropping frame");
      health_state.monitor.record_drop(health_observation);
      publish_health();
      return {};
    }
    return holoscan::make_unexpected(std::move(loan).error());
  }

  // From here on the frame is published, or the run fails. Recording it only now makes the
  // frames skipped above (unusable HSB timestamp, full tensor pool) count as lost for this one.
  // SIPL API v1 has no wasFrameDropped field; sequence gaps remain observable.
  bool frame_dropped = published_frames_.publish(seq) > 0U;
#if SIPL_V2
  frame_dropped = frame_dropped || img_meta.wasFrameDropped;
#endif
  if (frame_dropped) {
    options.flags |= holoscan::SampleFlags::kDegraded;
  }

  // RAW10 copies starting past the embedded top rows, matching the active-only tensor_bytes
  // computed above; raw_cpu_ptr itself stays unshifted, since HSB metadata parsing above reads
  // from the start of the full buffer, which is a separate boundary from SIPL's embedded lines.
  if (is_raw10 && (acquired.plane_offset[0] > acquired.buffer_size ||
                   raw_image_offset_ > acquired.buffer_size - acquired.plane_offset[0])) {
    return holoscan::make_unexpected(holoscan::Error{
        holoscan::ErrorCode::kInvalidArgument, "SIPLCaptureOp: RAW offset exceeds capture buffer"});
  }
  const std::uint64_t copy_offset = is_raw10
      ? acquired.plane_offset[0] + raw_image_offset_
      : is_yuv422 ? acquired.plane_offset[0] : 0;
  if (copy_offset > acquired.buffer_size ||
      static_cast<std::uint64_t>(tensor_bytes) > acquired.buffer_size - copy_offset) {
    return holoscan::make_unexpected(holoscan::Error{
        holoscan::ErrorCode::kFailure, "SIPLCaptureOp: RAW image exceeds capture buffer"});
  }
  const bool src_is_host = is_raw10 && raw_cpu_ptr != nullptr;
  const void* copy_src = static_cast<const std::uint8_t*>(
      src_is_host ? raw_cpu_ptr : acquired.cuda_ptr) + copy_offset;

  // Branch on the placement the compiled plan actually froze (read back from the loan) rather
  // than on memory_kind_ directly, so the declared and written placements cannot drift.
  // write() is for a device-resident allocation; write_host() is the only entry point admitted
  // for a host-accessible one.
  const holoscan::MemoryKind placement = loan->memory_kind();
  const bool dest_is_host = placement == holoscan::MemoryKind::kHost ||
                             placement == holoscan::MemoryKind::kPinnedHost;

  auto writer = dest_is_host ? loan->write_host() : loan->write(context.cuda_stream());
  if (!writer) {
    return holoscan::make_unexpected(std::move(writer).error());
  }

  // RAW10 source is a host-mapped NvSciBuf CPU pointer; NV12 source is an ISP device frame.
  // The destination is whichever placement was frozen above, so all four source/destination
  // combinations are possible (e.g. RAW10 on a kHost graph is HostToHost, not HostToDevice).
  cudaMemcpyKind copy_kind;
  if (src_is_host) {
    copy_kind = dest_is_host ? cudaMemcpyHostToHost : cudaMemcpyHostToDevice;
  } else {
    copy_kind = dest_is_host ? cudaMemcpyDeviceToHost : cudaMemcpyDeviceToDevice;
  }
  const auto stream = context.cuda_stream().get();
  const cudaError_t copy_err = cudaMemcpyAsync(
      writer->data(), copy_src, static_cast<std::size_t>(tensor_bytes), copy_kind, stream);
  if (copy_err != cudaSuccess) {
    return holoscan::make_unexpected(holoscan::Error{
        holoscan::ErrorCode::kFailure, "SIPLCaptureOp: cudaMemcpyAsync failed"});
  }

  // A device-to-device copy can return before it finishes. Complete the copy on the
  // writer's stream before SIPL may reuse the source, including host-output transfers.
  if (cudaStreamSynchronize(stream) != cudaSuccess) {
    return holoscan::make_unexpected(holoscan::Error{
        holoscan::ErrorCode::kFailure, "SIPLCaptureOp: image copy completion failed"});
  }

  // Copy complete; release the SIPL buffer so the capture pipeline can reuse the slot.
  frame_guard.release();

  auto committed = std::move(*writer).commit();
  if (!committed) {
    return holoscan::make_unexpected(std::move(committed).error());
  }

  holoscan::schema::ImageT descriptor;
  descriptor.width            = desc_width;
  descriptor.height           = desc_height;
  descriptor.encoding         = desc_encoding;
  // NV12's 8-bit samples need no precision statement (zero means "equals the container width").
  // CUSTOM states no organization at all, so there is no container to report RAW10's 10 bits of
  // precision within either -- the packed layout is documented out-of-band (see
  // tools/decode_sipl_frame.py), not through this field.
  descriptor.significant_bits = 0U;
  // The published tensor starts at full-sensor row embedded_top_lines_ (RAW10 only; the ISP
  // strips embedded rows before NV12 ever reaches this operator), and row 0 really is a sample
  // at that row now that the copy above skips the embedded rows instead of publishing them.
  descriptor.roi_offset_y     = is_raw10 ? static_cast<std::int32_t>(embedded_top_lines_) : 0;
  descriptor.exposure_time_ns = desc_exposure_ns;
  descriptor.gain             = desc_gain;
  // Only multi-plane NV12 needs plane records. Packed YUV422 carries pitch in Tensor strides.
  if (is_nv12) {
    // Chroma is subsampled by two vertically; image.fbs rounds an odd extent up so the last luma
    // row keeps a chroma row of its own, hence (desc_height + 1) / 2 rather than desc_height / 2.
    const auto nv12_uv_rows = (static_cast<std::uint64_t>(desc_height) + 1U) / 2U;
    descriptor.plane_layouts = {
        holoscan::schema::ImagePlaneLayout(
            0, desc_y_pitch,
            static_cast<std::uint64_t>(desc_y_pitch) * desc_height),
        holoscan::schema::ImagePlaneLayout(
            nv12_uv_offset, nv12_uv_pitch,
            static_cast<std::uint64_t>(nv12_uv_pitch) * nv12_uv_rows),
    };
  }
  // Frame identity: sequence number, capture timestamp, and coordinate frame name.
  descriptor.header = std::make_shared<holoscan::schema::HeaderT>();
  descriptor.header->frame_id = "sipl_camera_" + std::to_string(camera_index_);
  if (options.frame_id.has_value()) {
    descriptor.header->device_sequence = *options.frame_id;
  }
  if (options.capture_time) {
    descriptor.header->capture_timestamp_ns = options.capture_time->timestamp_ns;
  }
  if (auto fr = frame.emit_tensor(std::move(*loan), descriptor, options); !fr) {
    HOLOSCAN_LOG_ERROR("SIPLCaptureOp: frame.emit_tensor failed: {}", fr.error().message);
    health_state.monitor.record_drop(health_observation);
    publish_health();
    return fr;
  }
  health_state.monitor.record(health_observation, options.flags, seq, *capture_time);

  // After the frame: sensor_data is correlated to this frame's identity, so it must not be
  // published when the frame itself was not.
  auto metadata = make_sensor_metadata(img_meta, hsb_meta, isp_stats_ptr,
      desc_width, desc_height, nv12_uv_pitch, nv12_uv_offset);
  if (auto sr = sensor_data.emit(std::move(metadata), options); !sr) {
    HOLOSCAN_LOG_WARN("SIPLCaptureOp: failed to emit sensor_data: {}", sr.error().message);
  }
  publish_health();
  return {};
}

}  // namespace holoscan::camera
