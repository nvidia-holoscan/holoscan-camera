// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <stdexcept>

#include "sipl_capture_op/tests/sipl_service_test_access.hpp"

namespace holoscan::camera {


TEST(SIPLServiceLifecycle, ClearsCallbacksBeforeInitializationAndAfterAllocationFailure) {
  SIPLCaptureService service("", "", true);
  EXPECT_NO_THROW(service.set_frame_ready_callback(0U, {}));
  SIPLCaptureServiceTestAccess::initialize(service);
  EXPECT_THROW(SIPLCaptureServiceTestAccess::fail_allocation(service), std::runtime_error);
  EXPECT_TRUE(SIPLCaptureServiceTestAccess::empty(service));
  EXPECT_NO_THROW(service.set_frame_ready_callback(0U, {}));
  EXPECT_NO_THROW(service.set_frame_ready_callback(0U, {}));
  EXPECT_THROW(service.set_frame_ready_callback(0U, [] {}), std::out_of_range);
  EXPECT_NO_THROW(service.remove_operator_ref());
}

TEST(SIPLServiceLifecycle, SameServiceCanRegisterAgainAfterLastReferenceStops) {
  SIPLCaptureService service("", "", true);
  int notifications = 0;
  for (int generation = 0; generation < 2; ++generation) {
    SIPLCaptureServiceTestAccess::initialize(service);
    SIPLCaptureServiceTestAccess::retain(service);
    SIPLCaptureServiceTestAccess::pending_frame(service, true);
    service.set_frame_ready_callback(0U, [&] { ++notifications; });
    EXPECT_EQ(notifications, generation + 1);
    service.set_frame_ready_callback(0U, {});
    SIPLCaptureServiceTestAccess::pending_frame(service, false);
    service.remove_operator_ref();
    EXPECT_TRUE(SIPLCaptureServiceTestAccess::empty(service));
    EXPECT_NO_THROW(service.set_frame_ready_callback(0U, {}));
  }
}

TEST(SIPLServiceLifecycle, RegistrationWithoutPendingFrameDoesNotNotify) {
  SIPLCaptureService service("", "", true);
  SIPLCaptureServiceTestAccess::initialize(service);
  int notifications = 0;
  service.set_frame_ready_callback(0U, [&] { ++notifications; });
  EXPECT_EQ(notifications, 0);
  EXPECT_THROW(service.set_frame_ready_callback(1U, [] {}), std::out_of_range);
}

}  // namespace holoscan::camera
