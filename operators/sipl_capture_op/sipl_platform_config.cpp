// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#include "sipl_capture_op/sipl_platform_config.hpp"

#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace holoscan::camera {

std::uint32_t to_sipl_enable_mask(std::uint16_t link_mask) {
  constexpr unsigned kMaximumLinks = 8U;
  if ((link_mask >> kMaximumLinks) != 0U) {
    throw std::invalid_argument("A GMSL link mask cannot select a link above seven");
  }
  std::uint32_t enable_mask = 0U;
  for (unsigned link = 0U; link < kMaximumLinks; ++link) {
    if (((link_mask >> link) & 1U) != 0U) {
      enable_mask |= 1U << (4U * link);
    }
  }
  return enable_mask;
}

#if defined(NVSIPL_API_MAJOR_VERSION) && (NVSIPL_API_MAJOR_VERSION + 0 >= 2)

void restore_yuv422_formats(
    nvsipl::sensorconfig::SensorSystemConfig& config,
    const std::vector<YUV422SensorOverride>& overrides) {
  if (overrides.empty()) {
    return;
  }
  std::map<std::string, YUV422SensorOverride> formats;
  for (const auto& override : overrides) {
    if (override.sensor_name.empty()) {
      throw std::invalid_argument("A YUV422 sensor override requires a sensor name");
    }
    if (override.pixel_order != NVSIPL_PIXEL_ORDER_UYVY &&
        override.pixel_order != NVSIPL_PIXEL_ORDER_YUYV) {
      throw std::invalid_argument("A YUV422 sensor override must use UYVY or YUYV order");
    }
    if (!formats.emplace(override.sensor_name, override).second) {
      throw std::invalid_argument("A YUV422 sensor override name must be unique");
    }
  }

  std::set<std::string> matched_names;
  for (auto& module : config.modules) {
    auto* gmsl = std::get_if<nvsipl::sensorconfig::GmslModule>(&module.moduleType);
    if (gmsl == nullptr) continue;
    for (auto& sensor_variant : gmsl->sensorConfigs) {
      std::visit(
          [&](auto& sensor) {
            const auto found = formats.find(sensor.name);
            if (found == formats.end()) return;
            matched_names.insert(sensor.name);
            for (auto& channel : sensor.vcInfoList) {
              channel.inputFormat = NVSIPL_CAP_INPUT_FORMAT_TYPE_YUV422;
              channel.cfa = found->second.pixel_order;
            }
          }, sensor_variant);
    }
  }
  if (matched_names.size() != formats.size()) {
    throw std::invalid_argument("A YUV422 sensor override does not match the selected platform");
  }
}

std::vector<std::pair<std::string, std::string>> make_sipl_driver_environment(
    const nvsipl::sensorconfig::SensorSystemConfig& config,
    const std::vector<YUV422SensorOverride>& overrides) {
  if (overrides.empty()) return {};
  std::map<std::string, std::uint32_t> delays;
  for (const auto& override : overrides) {
    delays.emplace(override.sensor_name, override.link_restore_delay_ms);
  }
  std::uint32_t link_restore_delay_ms = 0U;
  std::map<std::uint32_t, bool> link_is_yuv;
  for (const auto& module : config.modules) {
    const auto* gmsl = std::get_if<nvsipl::sensorconfig::GmslModule>(&module.moduleType);
    if (gmsl == nullptr) {
      continue;
    }
    std::optional<bool> module_is_yuv;
    for (const auto& sensor_variant : gmsl->sensorConfigs) {
      std::visit(
          [&](const auto& sensor) {
            const auto delay = delays.find(sensor.name);
            if (delay != delays.end() && delay->second != 0U) {
              if (link_restore_delay_ms != 0U && link_restore_delay_ms != delay->second) {
                throw std::invalid_argument("YUV422 overrides must use one link-restore delay");
              }
              link_restore_delay_ms = delay->second;
            }
            for (const auto& channel : sensor.vcInfoList) {
              const bool is_yuv = channel.inputFormat == NVSIPL_CAP_INPUT_FORMAT_TYPE_YUV422;
              if (module_is_yuv.has_value() && *module_is_yuv != is_yuv) {
                throw std::invalid_argument("Conflicting sensor formats share a SIPL GMSL module");
              }
              module_is_yuv = is_yuv;
            }
          },
          sensor_variant);
    }
    if (gmsl->linkIndex != UINT32_MAX) {
      const auto [entry, inserted] = link_is_yuv.emplace(gmsl->linkIndex, module_is_yuv.value_or(false));
      if (!inserted && entry->second != module_is_yuv.value_or(false)) {
        throw std::invalid_argument("Conflicting sensor formats share a SIPL driver link key");
      }
    }
  }

  std::vector<std::pair<std::string, std::string>> environment;
  for (const auto& [link, is_yuv] : link_is_yuv) {
    environment.emplace_back("NVSIPL_SENSOR_INPUT_FORMAT_LINK" + std::to_string(link),
                             is_yuv ? "yuv422" : "raw");
  }
  if (link_restore_delay_ms != 0U) {
    environment.emplace_back("NVSIPL_VB1940_LINK_RESTORE_DELAY_MS",
                             std::to_string(link_restore_delay_ms));
  }
  return environment;
}

#endif

}  // namespace holoscan::camera
