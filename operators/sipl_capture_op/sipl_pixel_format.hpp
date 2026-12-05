// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace holoscan::camera {

/// Sensor input format, available without SIPL headers or a capture service.
/// RAW values mirror Hololink CSI; packed-YUV values are Camera-specific.
enum class SIPLPixelFormat : std::uint8_t { kRaw10 = 1, kRaw12 = 2, kUYVY = 3, kYUYV = 4 };

}  // namespace holoscan::camera
