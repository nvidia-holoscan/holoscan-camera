// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace holoscan::camera {

struct PackedYuv422Layout {
  std::array<std::int64_t, 2> shape;
  std::array<std::int64_t, 2> byte_strides;
  std::int64_t byte_span;
};

// A single-plane Image uses Tensor strides, including row padding, rather than plane_layouts.
inline PackedYuv422Layout packed_yuv422_layout(std::uint32_t width, std::uint32_t height,
                                               std::uint32_t pitch) {
  const std::int64_t row_bytes = 4 * ((static_cast<std::int64_t>(width) + 1) / 2);
  if (width == 0U || height == 0U || pitch < row_bytes ||
      static_cast<std::uint64_t>(height - 1U) * pitch + row_bytes >
          static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
    throw std::invalid_argument("Invalid packed YUV422 dimensions or row pitch");
  }
  return {
      {height, row_bytes}, {pitch, 1}, static_cast<std::int64_t>(height - 1U) * pitch + row_bytes};
}

}  // namespace holoscan::camera
