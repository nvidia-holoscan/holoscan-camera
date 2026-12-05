// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>

namespace holoscan::camera {

// SIPL has one owner per process. Keep its vendor-driver environment scoped to that owner.
//
// Thread-safety: the NvSIPL vendor driver reads its configuration from environment variables, so
// this class has to mutate the process environment with setenv()/unsetenv(). POSIX does not make
// those calls safe against concurrent getenv()/setenv()/putenv()/unsetenv() from other threads.
// The ownership flag below only prevents two ScopedSiplEnvironment instances from overlapping; it
// cannot synchronize code outside this class. Callers must therefore ensure that no other thread
// accesses the process environment while set() or restore() (including the destructor) runs,
// for example by initializing and tearing down SIPL before/after starting such threads.
// See "Process environment race during SIPL initialization" in SECURITY.md.
class ScopedSiplEnvironment {
 public:
  ScopedSiplEnvironment() = default;
  ScopedSiplEnvironment(const ScopedSiplEnvironment&) = delete;
  ScopedSiplEnvironment& operator=(const ScopedSiplEnvironment&) = delete;
  ~ScopedSiplEnvironment() { restore(); }

  void set(const std::string& name, const std::string& value) {
    if (!owns_environment_) {
      if (ownership().test_and_set(std::memory_order_acquire)) {
        throw std::runtime_error("Another SIPL session owns the driver environment");
      }
      owns_environment_ = true;
    }
    if (!saved_.contains(name)) {
      const char* previous = std::getenv(name.c_str());
      saved_.emplace(name, previous ? std::optional<std::string>{previous} : std::nullopt);
    }
    if (setenv(name.c_str(), value.c_str(), 1) != 0) {
      throw std::runtime_error("Failed to set SIPL driver environment " + name + ": " +
                               std::strerror(errno));
    }
  }

  void restore() noexcept {
    for (const auto& [name, previous] : saved_) {
      const int result =
          previous ? setenv(name.c_str(), previous->c_str(), 1) : unsetenv(name.c_str());
      if (result != 0) {
        std::fprintf(stderr, "Failed to restore SIPL driver environment %s: %s\n", name.c_str(),
                     std::strerror(errno));
      }
    }
    saved_.clear();
    if (owns_environment_) {
      owns_environment_ = false;
      ownership().clear(std::memory_order_release);
    }
  }

 private:
  static std::atomic_flag& ownership() {
    static std::atomic_flag flag = ATOMIC_FLAG_INIT;
    return flag;
  }
  bool owns_environment_{};
  std::map<std::string, std::optional<std::string>> saved_;
};

}  // namespace holoscan::camera
