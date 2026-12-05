// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <limits>
#include <ostream>
#include <stdexcept>

namespace sipl_frame_saver {

// Serialize active packed-YUV bytes; padding is not image data.
inline void write_packed_rows(std::ostream& output, const void* data, std::size_t rows,
                              std::size_t row_bytes, std::size_t pitch) {
  if (data == nullptr || rows == 0U || row_bytes == 0U || pitch < row_bytes ||
      row_bytes > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max()) ||
      rows - 1U > (std::numeric_limits<std::size_t>::max() - row_bytes) / pitch) {
    throw std::invalid_argument("Invalid packed-YUV frame layout");
  }
  const auto* bytes = static_cast<const char*>(data);
  if (pitch == row_bytes) {
    // The addressed-span check above also bounds this product in size_t.
    const auto total_bytes = rows * row_bytes;
    if (total_bytes > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
      throw std::invalid_argument("Packed-YUV frame exceeds the stream write limit");
    }
    output.write(bytes, static_cast<std::streamsize>(total_bytes));
    return;
  }
  for (std::size_t row = 0U; row < rows; ++row) {
    output.write(bytes + row * pitch, static_cast<std::streamsize>(row_bytes));
  }
}

}  // namespace sipl_frame_saver
