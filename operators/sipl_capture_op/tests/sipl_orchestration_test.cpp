// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "sipl_capture_op/tests/recording_sipl_camera.hpp"
#include "sipl_capture_op/tests/sipl_service_test_access.hpp"

#if defined(NVSIPL_API_MAJOR_VERSION) && (NVSIPL_API_MAJOR_VERSION + 0 >= 2)
namespace holoscan::camera {
namespace {
using Output = nvsipl::INvSIPLClient::ConsumerDesc::OutputType;

nvsipl::sensorconfig::ModuleConfig module(std::string name, std::uint32_t link,
                                          std::vector<std::uint32_t> ids, bool yuv) {
  nvsipl::sensorconfig::ModuleConfig result;
  result.name = name;
  result.transportId = 0U;
  nvsipl::sensorconfig::GmslModule gmsl;
  gmsl.linkIndex = link;
  for (auto id : ids) {
    nvsipl::sensorconfig::GmslCameraSensorConfig sensor;
    sensor.name = name + std::to_string(id);
    sensor.id = id;
    sensor.vcInfoList.emplace_back();
    auto& vc = sensor.vcInfoList.back();
    vc.inputFormat = yuv ? NVSIPL_CAP_INPUT_FORMAT_TYPE_YUV422 : NVSIPL_CAP_INPUT_FORMAT_TYPE_RAW10;
    vc.cfa = NVSIPL_PIXEL_ORDER_UYVY;
    vc.resolution.width = 1920U;
    vc.resolution.height = 1080U;
    gmsl.sensorConfigs.emplace_back(std::move(sensor));
  }
  result.moduleType = std::move(gmsl);
  return result;
}

nvsipl::sensorconfig::SensorSystemConfig rig() {
  nvsipl::sensorconfig::SensorSystemConfig config;
  nvsipl::sensorconfig::TransportConfig transport;
  transport.transportId = 0U;
  transport.name = "test_deserializer";
  transport.transportType = nvsipl::sensorconfig::GmslTransportConfig{};
  config.transports.push_back(std::move(transport));
  // Deliberately reordered, sparse IDs, and two sensors on one module.
  config.modules.push_back(module("wrist", 2U, {11U}, true));
  config.modules.push_back(module("head", 0U, {7U, 2U}, false));
  config.modules.push_back(module("masked", 1U, {5U}, true));
  return config;
}

TEST(SIPLOrchestration, RealApplyMaskPreservesSelectedSensorIdsAndPipelineModes) {
  if (!std::ifstream("/proc/device-tree/model").good()) {
    GTEST_SKIP() << "Real SIPL Query requires a Jetson BSP and visible device tree";
  }
  auto query = nvsipl::INvSIPLCameraQuery::GetInstance();
  ASSERT_NE(query, nullptr);
  ASSERT_EQ(query->ParseDatabase(), nvsipl::NVSIPL_STATUS_OK);
  for (const bool reverse : {false, true}) {
    auto config = rig();
    if (reverse) std::ranges::reverse(config.modules);
    ASSERT_EQ(query->ApplyMask(config, {to_sipl_enable_mask(0x5U)}), nvsipl::NVSIPL_STATUS_OK);
    ASSERT_EQ(config.modules.size(), 2U);
    for (const auto& item : config.modules) EXPECT_NE(item.name, "masked");
    SIPLCaptureService service("", "", false);
    auto camera = std::make_unique<nvsipl::RecordingSiplCamera>();
    auto* calls = camera.get();
    SIPLCaptureServiceTestAccess::configure(service, config, std::move(camera));
    EXPECT_EQ(calls->platform.modules.size(), 2U);
    EXPECT_EQ(calls->pipelines,
              (std::vector<std::pair<std::uint32_t, bool>>{{2U, true}, {7U, true}, {11U, false}}));
    for (std::uint32_t index = 0; index < 3U; ++index) {
      SIPLCaptureServiceTestAccess::register_images(service, index, Output::ICP);
      if (index < 2U) {
        SIPLCaptureServiceTestAccess::register_images(service, index, Output::ISP0);
      }
    }
    EXPECT_EQ(calls->images, (std::vector<std::pair<std::uint32_t, Output>>{{2U, Output::ICP},
                                                                            {2U, Output::ISP0},
                                                                            {7U, Output::ICP},
                                                                            {7U, Output::ISP0},
                                                                            {11U, Output::ICP}}));
    SIPLCaptureServiceTestAccess::reset(service);
  }
}

TEST(SIPLOrchestration, UnmaskedRigKeepsSparseIdsWithReorderedModules) {
  for (const bool reverse : {false, true}) {
    auto config = rig();
    if (reverse) std::ranges::reverse(config.modules);
    SIPLCaptureService service("", "", false);
    auto camera = std::make_unique<nvsipl::RecordingSiplCamera>();
    auto* calls = camera.get();
    SIPLCaptureServiceTestAccess::configure(service, config, std::move(camera));
    EXPECT_EQ(calls->pipelines, (std::vector<std::pair<std::uint32_t, bool>>{
                                    {2U, true}, {5U, false}, {7U, true}, {11U, false}}));
    SIPLCaptureServiceTestAccess::reset(service);
  }
}

TEST(SIPLOrchestration, StartFailureAndRepeatedStopStartReleaseWorkersAndState) {
  SIPLCaptureService service("", "", false);
  for (const bool fail : {true, false, false}) {
    auto camera = std::make_unique<nvsipl::RecordingSiplCamera>();
    camera->fail_start = fail;
    SIPLCaptureServiceTestAccess::configure(service, rig(), std::move(camera));
    // NvSci allocations are outside this fake backend. Use real service startup/worker cleanup.
    SIPLCaptureServiceTestAccess::buffers_ready(service);
    if (fail) {
      EXPECT_THROW(service.add_operator_ref(), std::runtime_error);
    } else {
      ASSERT_NO_THROW(service.add_operator_ref());
      ASSERT_NO_THROW(service.set_frame_ready_callback(0U, [] {}));
      service.set_frame_ready_callback(0U, {});
      service.remove_operator_ref();
    }
    EXPECT_TRUE(SIPLCaptureServiceTestAccess::empty(service));
    EXPECT_NO_THROW(service.set_frame_ready_callback(0U, {}));
  }
}

TEST(SIPLOrchestration, PipelineFailureCanBeCleanedUpAndRetriedOnSameService) {
  SIPLCaptureService service("", "", false);
  auto camera = std::make_unique<nvsipl::RecordingSiplCamera>();
  camera->fail_sensor = 7U;
  EXPECT_THROW(SIPLCaptureServiceTestAccess::configure(service, rig(), std::move(camera)),
               std::runtime_error);
  SIPLCaptureServiceTestAccess::reset(service);
  EXPECT_NO_THROW(service.set_frame_ready_callback(0U, {}));
  auto recovered = std::make_unique<nvsipl::RecordingSiplCamera>();
  auto* calls = recovered.get();
  EXPECT_NO_THROW(SIPLCaptureServiceTestAccess::configure(service, rig(), std::move(recovered)));
  EXPECT_EQ(calls->pipelines.size(), 4U);
  SIPLCaptureServiceTestAccess::reset(service);
}

TEST(SIPLOrchestration, RejectsDuplicateSensorIdsBeforeConfiguringPipelines) {
  auto config = rig();
  config.modules.push_back(module("duplicate", 3U, {2U}, false));
  SIPLCaptureService service("", "", false);
  auto camera = std::make_unique<nvsipl::RecordingSiplCamera>();
  auto* calls = camera.get();
  EXPECT_THROW(SIPLCaptureServiceTestAccess::configure(service, config, std::move(camera)),
               std::runtime_error);
  EXPECT_TRUE(calls->pipelines.empty());
  SIPLCaptureServiceTestAccess::reset(service);
}

}  // namespace
}  // namespace holoscan::camera
#endif
