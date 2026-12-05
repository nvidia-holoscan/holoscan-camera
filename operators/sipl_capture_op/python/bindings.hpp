// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <nanobind/nanobind.h>

namespace holoscan::camera {

/// Add the SIPL service, camera information, formats, and YUV422 override to the provider module.
/// nanobind registers a C++ type once per process, so a module imported again attaches the types
/// already registered instead.
void bind_sipl_types(nanobind::module_& module);

}  // namespace holoscan::camera
