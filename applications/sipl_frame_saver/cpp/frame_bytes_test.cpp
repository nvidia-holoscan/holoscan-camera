// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#include "applications/sipl_frame_saver/cpp/frame_bytes.hpp"

#include <gtest/gtest.h>

#include <array>
#include <limits>
#include <sstream>
#include <string>

TEST(SIPLFrameSaver, SavesPaddedRowsWithoutTruncatingTheLastRow) {
  // Last row has no trailing padding, as in SIPLCaptureOp's Tensor loan.
  const std::array<char, 20> bytes{'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', '_', '_',
                                   '_', '_', 'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p'};
  std::ostringstream output;
  sipl_frame_saver::write_packed_rows(output, bytes.data(), 2U, 8U, 12U);
  EXPECT_EQ(output.str(), "abcdefghijklmnop");
}

TEST(SIPLFrameSaver, SavesTightRowsAndRejectsInvalidLayouts) {
  const std::string bytes = "abcdefgh";
  std::ostringstream output;
  sipl_frame_saver::write_packed_rows(output, bytes.data(), 2U, 4U, 4U);
  EXPECT_EQ(output.str(), bytes);
  EXPECT_THROW(sipl_frame_saver::write_packed_rows(output, bytes.data(), 2U, 4U, 3U),
               std::invalid_argument);
  EXPECT_THROW(sipl_frame_saver::write_packed_rows(output, nullptr, 2U, 4U, 4U),
               std::invalid_argument);
}

namespace {
class CountingBuffer : public std::stringbuf {
 public:
  std::size_t writes = 0;

 protected:
  std::streamsize xsputn(const char* data, std::streamsize size) override {
    ++writes;
    return std::stringbuf::xsputn(data, size);
  }
};
}  // namespace

TEST(SIPLFrameSaver, UsesOneWriteForTightRowsAndOnePerPaddedRow) {
  const std::string pixels = "abcdefghijklmnop";
  CountingBuffer tight;
  std::ostream tight_output(&tight);
  sipl_frame_saver::write_packed_rows(tight_output, pixels.data(), 2U, 8U, 8U);
  EXPECT_EQ(tight.writes, 1U);
  EXPECT_EQ(tight.str(), pixels);
  const std::string padded = "abcdefgh____ijklmnop";
  CountingBuffer rows;
  std::ostream row_output(&rows);
  sipl_frame_saver::write_packed_rows(row_output, padded.data(), 2U, 8U, 12U);
  EXPECT_EQ(rows.writes, 2U);
  EXPECT_EQ(rows.str(), pixels);
}

TEST(SIPLFrameSaver, RejectsTotalSizeOverflowBeforeWriting) {
  CountingBuffer buffer;
  std::ostream output(&buffer);
  const char byte = 0;
  EXPECT_THROW(sipl_frame_saver::write_packed_rows(
                   output, &byte, std::numeric_limits<std::size_t>::max() / 2U + 1U, 2U, 2U),
               std::invalid_argument);
  EXPECT_THROW(
      sipl_frame_saver::write_packed_rows(
          output, &byte,
          static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max()) / 2U + 1U, 2U, 2U),
      std::invalid_argument);
  EXPECT_EQ(buffer.writes, 0U);
}
