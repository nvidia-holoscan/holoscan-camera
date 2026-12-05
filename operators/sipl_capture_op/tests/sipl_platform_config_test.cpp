// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#include "sipl_capture_op/sipl_platform_config.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <holoscan/memory/tensor_storage.hpp>
#include <holoscan/sensor_io/image_metadata.hpp>

#include "sipl_capture_op/packed_yuv422_layout.hpp"
#include "sipl_capture_op/scoped_sipl_environment.hpp"

namespace holoscan::camera {
namespace {

TEST(SIPLPackedYuv422, PublishesStandardEncodingsWithPaddedTensorRows) {
  const auto layout = packed_yuv422_layout(4U, 3U, 16U);
  EXPECT_EQ(layout.byte_span, 40);
  auto bytes = std::make_shared<std::vector<std::uint8_t>>(layout.byte_span);
  constexpr DLDataType dtype{static_cast<std::uint8_t>(kDLUInt), 8U, 1U};
  auto tensor = holoscan::make_tensor(
      layout.shape, dtype, std::span<const std::int64_t>{layout.byte_strides},
      holoscan::MemoryStorageType::kSystem, bytes->data(),
      [bytes](void*) -> holoscan::expected<void, holoscan::Error> { return {}; });
  ASSERT_TRUE(tensor);
  // nbytes counts logical pixels, not the addressed span including padding.
  EXPECT_EQ(tensor->nbytes(), 24);
  for (const auto encoding :
       {holoscan::schema::ImageEncoding_UYVY, holoscan::schema::ImageEncoding_YUYV}) {
    holoscan::schema::ImageMetadataOptions options{.height = 3, .width = 4, .encoding = encoding};
    auto metadata = holoscan::schema::build_image_metadata(*tensor, options);
    ASSERT_TRUE(metadata);
    auto parsed = holoscan::schema::parse_image_metadata(*metadata);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->image->encoding(), encoding);
    auto decoded = holoscan::schema::image_tensor_metadata(*parsed);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->rank, 2U);
    EXPECT_EQ(decoded->dlpack_strides[0], 16);
    EXPECT_EQ(decoded->dlpack_strides[1], 1);
    options.plane_layouts = {holoscan::schema::ImagePlaneLayout{0U, 16U, 40U}};
    EXPECT_FALSE(holoscan::schema::build_image_metadata(*tensor, options));
  }
}

TEST(SIPLPackedYuv422, ValidatesGeometryAndExcludesTrailingPaddingFromTheCopy) {
  EXPECT_EQ(packed_yuv422_layout(4U, 1U, 16U).byte_span, 8);
  EXPECT_EQ(packed_yuv422_layout(3U, 2U, 12U).byte_span, 20);
  EXPECT_THROW(static_cast<void>(packed_yuv422_layout(0U, 3U, 16U)), std::invalid_argument);
  EXPECT_THROW(static_cast<void>(packed_yuv422_layout(4U, 0U, 16U)), std::invalid_argument);
  EXPECT_THROW(static_cast<void>(packed_yuv422_layout(4U, 3U, 7U)), std::invalid_argument);
}

class RestoreTestEnvironment {
 public:
  explicit RestoreTestEnvironment(const char* name) : name_(name) {
    if (const char* value = std::getenv(name)) previous_ = value;
  }
  ~RestoreTestEnvironment() {
    if (previous_) {
      setenv(name_, previous_->c_str(), 1);
    } else {
      unsetenv(name_);
    }
  }

 private:
  const char* name_;
  std::optional<std::string> previous_;
};

TEST(SIPLDriverEnvironment, RestoresUnsetAndEmptyValuesAfterFailure) {
  constexpr const char* name = "HOLOSCAN_CAMERA_TEST_DRIVER_ENV";
  RestoreTestEnvironment preserve{name};
  ASSERT_EQ(unsetenv(name), 0);
  try {
    ScopedSiplEnvironment environment;
    environment.set(name, "override");
    throw std::runtime_error("Initialization failed");
  } catch (const std::runtime_error&) {
  }
  EXPECT_EQ(std::getenv(name), nullptr);
  ASSERT_EQ(setenv(name, "", 1), 0);
  {
    ScopedSiplEnvironment environment;
    environment.set(name, "override");
  }
  ASSERT_NE(std::getenv(name), nullptr);
  EXPECT_STREQ(std::getenv(name), "");
}

TEST(SIPLDriverEnvironment, RestoresOriginalValuesAfterRepeatedWritesAndRestart) {
  constexpr const char* name = "HOLOSCAN_CAMERA_TEST_DRIVER_ENV";
  RestoreTestEnvironment preserve{name};
  ASSERT_EQ(setenv(name, "original", 1), 0);
  ScopedSiplEnvironment environment;
  environment.set(name, "first");
  environment.set(name, "second");
  EXPECT_STREQ(std::getenv(name), "second");
  environment.restore();
  EXPECT_STREQ(std::getenv(name), "original");
  environment.set(name, "restart");
  environment.restore();
  EXPECT_STREQ(std::getenv(name), "original");
}

TEST(SIPLDriverEnvironment, RejectsOverlappingOwnersWithoutChangingTheEnvironment) {
  constexpr const char* name = "HOLOSCAN_CAMERA_TEST_DRIVER_ENV";
  RestoreTestEnvironment preserve{name};
  ScopedSiplEnvironment first;
  ScopedSiplEnvironment second;
  first.set(name, "first");
  EXPECT_THROW(second.set(name, "second"), std::runtime_error);
  EXPECT_STREQ(std::getenv(name), "first");
  first.restore();
  EXPECT_NO_THROW(second.set(name, "second"));
  EXPECT_STREQ(std::getenv(name), "second");
}

#if defined(NVSIPL_API_MAJOR_VERSION) && (NVSIPL_API_MAJOR_VERSION + 0 >= 2)

nvsipl::sensorconfig::ModuleConfig make_gmsl_module(std::string name, std::uint32_t link,
                                                    std::string sensor_name) {
  nvsipl::sensorconfig::GmslCameraSensorConfig sensor;
  sensor.name = std::move(sensor_name);
  sensor.vcInfoList.emplace_back();
  sensor.vcInfoList.back().inputFormat = NVSIPL_CAP_INPUT_FORMAT_TYPE_RAW12;
  nvsipl::sensorconfig::GmslModule gmsl;
  gmsl.linkIndex = link;
  gmsl.sensorConfigs.emplace_back(std::move(sensor));
  nvsipl::sensorconfig::ModuleConfig module;
  module.name = std::move(name);
  module.moduleType = std::move(gmsl);
  return module;
}

#endif

TEST(SIPLPlatformConfig, ConvertsPlainLinkMask) {
  EXPECT_EQ(to_sipl_enable_mask(0x000DU), 0x1101U);
  EXPECT_EQ(to_sipl_enable_mask(0x0001U), 0x0001U);
  EXPECT_EQ(to_sipl_enable_mask(0x0080U), 0x10000000U);
  EXPECT_EQ(to_sipl_enable_mask(0U), 0U);
  EXPECT_THROW(static_cast<void>(to_sipl_enable_mask(0x0100U)), std::invalid_argument);
}

#if defined(NVSIPL_API_MAJOR_VERSION) && (NVSIPL_API_MAJOR_VERSION + 0 >= 2)

std::vector<std::pair<std::string, std::string>> restore_and_make_environment(
    nvsipl::sensorconfig::SensorSystemConfig& config,
    const std::vector<YUV422SensorOverride>& overrides) {
  restore_yuv422_formats(config, overrides);
  return make_sipl_driver_environment(config, overrides);
}

TEST(SIPLPlatformConfig, RestoresSelectedYUV422Sensors) {
  nvsipl::sensorconfig::SensorSystemConfig config;
  config.modules.push_back(make_gmsl_module("head", 0U, "raw_sensor"));
  config.modules.push_back(make_gmsl_module("wrist", 2U, "yuv_sensor"));

  const auto environment = restore_and_make_environment(
      config, {{.sensor_name = "yuv_sensor", .pixel_order = NVSIPL_PIXEL_ORDER_UYVY}});

  const auto& raw = std::get<nvsipl::sensorconfig::GmslCameraSensorConfig>(
      std::get<nvsipl::sensorconfig::GmslModule>(config.modules[0].moduleType).sensorConfigs[0]);
  const auto& yuv = std::get<nvsipl::sensorconfig::GmslCameraSensorConfig>(
      std::get<nvsipl::sensorconfig::GmslModule>(config.modules[1].moduleType).sensorConfigs[0]);
  EXPECT_EQ(raw.vcInfoList[0].inputFormat, NVSIPL_CAP_INPUT_FORMAT_TYPE_RAW12);
  EXPECT_EQ(yuv.vcInfoList[0].inputFormat, NVSIPL_CAP_INPUT_FORMAT_TYPE_YUV422);
  EXPECT_EQ(yuv.vcInfoList[0].cfa, NVSIPL_PIXEL_ORDER_UYVY);
  EXPECT_EQ(environment, (std::vector<std::pair<std::string, std::string>>{
                             {"NVSIPL_SENSOR_INPUT_FORMAT_LINK0", "raw"},
                             {"NVSIPL_SENSOR_INPUT_FORMAT_LINK2", "yuv422"},
                         }));
}

TEST(SIPLPlatformConfig, PreservesEepromAddressesWhenRestoringYuvFormats) {
  nvsipl::sensorconfig::SensorSystemConfig config;
  config.modules.push_back(make_gmsl_module("head", 0U, "raw_sensor"));
  config.modules.push_back(make_gmsl_module("wrist", 2U, "yuv_sensor"));
  auto& head = std::get<nvsipl::sensorconfig::GmslModule>(config.modules[0].moduleType);
  auto& wrist = std::get<nvsipl::sensorconfig::GmslModule>(config.modules[1].moduleType);
  // Exercise a grouped RAW module and both explicit and driver-assigned EEPROM aliases.
  head.sensorConfigs.push_back(head.sensorConfigs.front());
  for (auto* module : {&head, &wrist}) {
    module->eepromConfigs.resize(2U);
    module->eepromConfigs[0].address.i2cAddress = 0x50U;
    module->eepromConfigs[0].address.virtualI2CAddress = 0x55U;
    module->eepromConfigs[1].address.i2cAddress = 0x51U;
  }

  static_cast<void>(restore_and_make_environment(
      config, {{.sensor_name = "yuv_sensor", .link_restore_delay_ms = 10U}}));

  for (const auto* module : {&head, &wrist}) {
    EXPECT_EQ(module->eepromConfigs[0].address.i2cAddress, 0x50U);
    ASSERT_TRUE(module->eepromConfigs[0].address.virtualI2CAddress.has_value());
    EXPECT_EQ(*module->eepromConfigs[0].address.virtualI2CAddress, 0x55U);
    EXPECT_EQ(module->eepromConfigs[1].address.i2cAddress, 0x51U);
    EXPECT_FALSE(module->eepromConfigs[1].address.virtualI2CAddress.has_value());
  }
}

TEST(SIPLPlatformConfig, RejectsConflictingFormatsOnTheSameDriverLink) {
  nvsipl::sensorconfig::SensorSystemConfig config;
  config.modules.push_back(make_gmsl_module("head", 0U, "raw_sensor"));
  config.modules.push_back(make_gmsl_module("wrist", 0U, "yuv_sensor"));
  EXPECT_THROW(static_cast<void>(restore_and_make_environment(config, {{.sensor_name = "yuv_sensor"}})),
               std::invalid_argument);
}

TEST(SIPLPlatformConfig, RejectsMixedFormatsWithinOneModuleInEitherSensorOrder) {
  for (const bool yuv_first : {false, true}) {
    nvsipl::sensorconfig::SensorSystemConfig config;
    config.modules.push_back(make_gmsl_module("grouped", 0U,
                                              yuv_first ? "yuv_sensor" : "raw_sensor"));
    auto second = make_gmsl_module("second", 0U, yuv_first ? "raw_sensor" : "yuv_sensor");
    auto& grouped = std::get<nvsipl::sensorconfig::GmslModule>(config.modules[0].moduleType);
    grouped.sensorConfigs.push_back(
        std::get<nvsipl::sensorconfig::GmslModule>(second.moduleType).sensorConfigs.front());
    EXPECT_THROW(static_cast<void>(restore_and_make_environment(config, {{.sensor_name = "yuv_sensor"}})),
                 std::invalid_argument);
  }
}

TEST(SIPLPlatformConfig, AcceptsUniformFormatsWithinGroupedModules) {
  nvsipl::sensorconfig::SensorSystemConfig config;
  config.modules.push_back(make_gmsl_module("head", 0U, "raw_sensor"));
  config.modules.push_back(make_gmsl_module("wrist", 2U, "yuv_sensor"));
  for (auto& module : config.modules) {
    auto& grouped = std::get<nvsipl::sensorconfig::GmslModule>(module.moduleType);
    grouped.sensorConfigs.push_back(grouped.sensorConfigs.front());
  }
  const auto environment = restore_and_make_environment(config, {{.sensor_name = "yuv_sensor"}});
  EXPECT_EQ(environment, (std::vector<std::pair<std::string, std::string>>{
                             {"NVSIPL_SENSOR_INPUT_FORMAT_LINK0", "raw"},
                             {"NVSIPL_SENSOR_INPUT_FORMAT_LINK2", "yuv422"},
                         }));
}

TEST(SIPLPlatformConfig, AcceptsMatchingFormatsOnTheSameDriverLink) {
  nvsipl::sensorconfig::SensorSystemConfig config;
  config.modules.push_back(make_gmsl_module("left", 0U, "yuv_sensor"));
  config.modules.push_back(make_gmsl_module("right", 0U, "yuv_sensor"));
  const auto environment = restore_and_make_environment(config, {{.sensor_name = "yuv_sensor"}});
  ASSERT_EQ(environment.size(), 1U);
  EXPECT_EQ(environment[0],
            (std::pair<std::string, std::string>{"NVSIPL_SENSOR_INPUT_FORMAT_LINK0", "yuv422"}));
}

TEST(SIPLPlatformConfig, UnassignedLinksDoNotCreateADriverKey) {
  nvsipl::sensorconfig::SensorSystemConfig config;
  config.modules.push_back(make_gmsl_module("head", UINT32_MAX, "raw_sensor"));
  config.modules.push_back(make_gmsl_module("wrist", UINT32_MAX, "yuv_sensor"));
  EXPECT_TRUE(restore_and_make_environment(config, {{.sensor_name = "yuv_sensor"}}).empty());
}

TEST(SIPLPlatformConfig, IgnoresMaskedModulesWhenBuildingDriverSettings) {
  nvsipl::sensorconfig::SensorSystemConfig config;
  config.modules.push_back(make_gmsl_module("head", 0U, "raw_sensor"));
  config.modules.push_back(make_gmsl_module("wrist", 0U, "yuv_sensor"));
  const std::vector<YUV422SensorOverride> overrides{
      {.sensor_name = "yuv_sensor", .link_restore_delay_ms = 10U}};
  restore_yuv422_formats(config, overrides);
  EXPECT_THROW(static_cast<void>(make_sipl_driver_environment(config, overrides)),
               std::invalid_argument);
  // Model ApplyMask removing the wrist: its format and delay must no longer affect link zero.
  config.modules.pop_back();
  EXPECT_EQ(make_sipl_driver_environment(config, overrides),
            (std::vector<std::pair<std::string, std::string>>{
                {"NVSIPL_SENSOR_INPUT_FORMAT_LINK0", "raw"}}));
}

TEST(SIPLPlatformConfig, RejectsUnknownOverridesBeforeMasking) {
  nvsipl::sensorconfig::SensorSystemConfig config;
  config.modules.push_back(make_gmsl_module("head", 0U, "raw_sensor"));
  EXPECT_THROW(restore_yuv422_formats(config, {{.sensor_name = "typo"}}), std::invalid_argument);
}

#endif

}  // namespace
}  // namespace holoscan::camera
