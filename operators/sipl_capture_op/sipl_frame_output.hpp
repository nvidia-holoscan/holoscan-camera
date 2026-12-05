// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

#include <holoscan/core/tensor_contract.hpp>
#include <holoscan/core/tensor_dtype.hpp>
#include <holoscan/sensor_io/sensor_schema_package.hpp>

#include "sipl_capture_op/sipl_pixel_format.hpp"

namespace holoscan::camera {

/// Encodings supported by SIPLCaptureOp's acquired-buffer path.
// cpplint mistakes the scoped enum initializer for a namespace body.
inline constexpr std::array kSiplFrameEncodings{
    holoscan::schema::ImageEncoding_NV12, holoscan::schema::ImageEncoding_CUSTOM,
    // NOLINTNEXTLINE(whitespace/indent_namespace)
    holoscan::schema::ImageEncoding_YUYV, holoscan::schema::ImageEncoding_UYVY};

[[nodiscard]] constexpr bool sipl_frame_encoding_supported(
    holoscan::schema::ImageEncoding encoding) noexcept {
  return std::ranges::find(kSiplFrameEncodings, encoding) != kSiplFrameEncodings.end();
}

/// Expected output encoding for the sensor mode; packed YUV always bypasses the ISP.
/// RAW12 in raw mode still needs a capture-path implementation; CUSTOM does not add that support.
[[nodiscard]] constexpr holoscan::schema::ImageEncoding sipl_frame_encoding(
    SIPLPixelFormat pixel_format, bool raw_output) noexcept {
  if (pixel_format == SIPLPixelFormat::kUYVY) return holoscan::schema::ImageEncoding_UYVY;
  if (pixel_format == SIPLPixelFormat::kYUYV) return holoscan::schema::ImageEncoding_YUYV;
  return raw_output ? holoscan::schema::ImageEncoding_CUSTOM : holoscan::schema::ImageEncoding_NV12;
}

inline constexpr std::uint64_t kSiplMaxFrameBytes = 64ULL * 1024ULL * 1024ULL;

inline holoscan::TensorOutputSpec sipl_frame_output_spec(
    holoscan::MemoryKind memory_kind,
    std::optional<holoscan::schema::ImageEncoding> encoding = std::nullopt) {
  // RAW10/NV12 use flat byte storage; packed YUV422 uses two axes with row padding.
  // Per-axis bounds would require every loan to have both axes, rejecting flat storage.
  // The rank and addressed-byte-span limits bound both representations.
  holoscan::TensorOutputSpec result{
      .representation = {.memory_kind = memory_kind, .dtype = holoscan::dtype::kUInt8},
      .bounds = holoscan::TensorBounds{.max_rank = 2U, .max_byte_span = kSiplMaxFrameBytes},
      .storage = holoscan::TensorOutputStorage::kRuntimePool,
      .ranks = {1U, 2U},
  };
  if (encoding) {
    const bool packed = *encoding == holoscan::schema::ImageEncoding_YUYV ||
                        *encoding == holoscan::schema::ImageEncoding_UYVY;
    result.ranks = {};
    result.representation.rank = packed ? 2U : 1U;
  }
  return result;
}

}  // namespace holoscan::camera
