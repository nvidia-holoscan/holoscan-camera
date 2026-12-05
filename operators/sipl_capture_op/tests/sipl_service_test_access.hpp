// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <memory>
#include <utility>

#include "sipl_capture_op/sipl_capture_service.hpp"

namespace holoscan::camera {

// Seed only the internal state needed to exercise cleanup without opening a physical camera.
class SIPLCaptureServiceTestAccess {
 public:
  static void configure(SIPLCaptureService& service, const sipl_compat::SystemConfig& config,
                        std::unique_ptr<nvsipl::INvSIPLCamera> camera) {
    service.sipl_config_ = config;
    service.sipl_camera_ = std::move(camera);
    service.discover_sensor_endpoints();
    service.configure_pipelines();
  }
  static void register_images(SIPLCaptureService& service, std::uint32_t index,
                              nvsipl::INvSIPLClient::ConsumerDesc::OutputType output) {
    service.register_buffers(index, output, {});
  }
  static void reset(SIPLCaptureService& service) { service.teardown_initialized_state(); }
  static void initialize(SIPLCaptureService& service) {
    service.per_camera_state_.resize(1U);
    service.initialized_ = true;
  }
  static void fail_allocation(SIPLCaptureService& service) {
    // No NvSci module: the real allocator fails before accessing a SIPL camera or CUDA device.
    service.start_buffers();
  }
  static void buffers_ready(SIPLCaptureService& service) {
    service.initialized_ = true;
    service.buffers_started_ = true;
  }
  static void retain(SIPLCaptureService& service) {
    service.operator_ref_count_ = 1U;
    service.buffers_started_ = true;
  }
  static void pending_frame(SIPLCaptureService& service, bool pending) {
    // Only used as a presence marker; no buffer method is called in these tests.
    service.per_camera_state_.at(0).buffer_raw_ =
        pending ? reinterpret_cast<nvsipl::INvSIPLClient::INvSIPLBuffer*>(std::uintptr_t{1})
                : nullptr;
  }
  static bool empty(const SIPLCaptureService& service) {
    return service.per_camera_state_.empty() && !service.initialized_ &&
           !service.buffers_started_ && service.operator_ref_count_ == 0U;
  }
};

}  // namespace holoscan::camera
