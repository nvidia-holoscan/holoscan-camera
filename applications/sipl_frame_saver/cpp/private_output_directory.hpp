// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#ifndef APPLICATIONS_SIPL_FRAME_SAVER_CPP_PRIVATE_OUTPUT_DIRECTORY_HPP_
#define APPLICATIONS_SIPL_FRAME_SAVER_CPP_PRIVATE_OUTPUT_DIRECTORY_HPP_

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <filesystem>  // NOLINT(build/c++17)
#include <stdexcept>
#include <string>
#include <system_error>

namespace holoscan::camera {

// Prepare the directory before either saver starts. Never chmod a caller's existing directory
// or follow a pre-created symlink in /tmp. Parent directories must be trusted operator paths.
inline void prepare_private_output_directory(std::string path) {
  while (path.size() > 1 && path.back() == '/') path.pop_back();
  const auto parent = std::filesystem::path(path).parent_path();
  if (!parent.empty()) std::filesystem::create_directories(parent);
  if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) {
    throw std::system_error(errno, std::generic_category(), "Cannot create output directory");
  }
  const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    throw std::system_error(errno, std::generic_category(), "Cannot open output directory");
  }
  struct stat info {};
  const int result = ::fstat(fd, &info);
  const int error = errno;
  ::close(fd);
  if (result != 0) {
    throw std::system_error(error, std::generic_category(), "Cannot inspect output directory");
  }
  if (info.st_uid != ::geteuid() || (info.st_mode & 0077) != 0) {
    throw std::runtime_error("Output directory must be owned by the current user and private: " +
                             path + "; choose a private --output-dir with mode 0700");
  }
}

}  // namespace holoscan::camera

#endif  // APPLICATIONS_SIPL_FRAME_SAVER_CPP_PRIVATE_OUTPUT_DIRECTORY_HPP_
