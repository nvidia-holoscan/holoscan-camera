// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <NvSIPLCameraTypes.hpp>

namespace holoscan::camera {

/// Describe a packed YUV422 sensor whose format must be restored after SIPL query parsing.
struct YUV422SensorOverride {
  std::string sensor_name;
  std::uint32_t pixel_order{NVSIPL_PIXEL_ORDER_UYVY};
  // Vendor-driver environment setting; stock R39.2.1 drivers do not read it.
  std::uint32_t link_restore_delay_ms{};
};

/// Convert a plain GMSL link mask into SIPL's nibble-per-link enable mask.
/// @param link_mask Plain mask whose bit N selects GMSL link N.
/// @return SIPL enable mask accepted by `INvSIPLCameraQuery::ApplyMask()`.
/// @throws std::invalid_argument when a bit above link seven is set.
[[nodiscard]] std::uint32_t to_sipl_enable_mask(std::uint16_t link_mask);

#if defined(NVSIPL_API_MAJOR_VERSION) && (NVSIPL_API_MAJOR_VERSION + 0 >= 2)

/// Restore packed YUV422 input formats omitted by SIPL's JSON query parser.
/// @param config Parsed sensor-system configuration to update.
/// @param overrides Generic sensor-name and pixel-order overrides.
void restore_yuv422_formats(
    nvsipl::sensorconfig::SensorSystemConfig& config,
    const std::vector<YUV422SensorOverride>& overrides);

/// Check selected modules and create driver settings after format restoration and link masking.
/// Overrides for sensors removed by the mask do not contribute driver settings.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> make_sipl_driver_environment(
    const nvsipl::sensorconfig::SensorSystemConfig& config,
    const std::vector<YUV422SensorOverride>& overrides);

#endif

}  // namespace holoscan::camera
