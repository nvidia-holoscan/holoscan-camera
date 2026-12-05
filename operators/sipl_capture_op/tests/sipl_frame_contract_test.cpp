// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

// clang-format off
#include <array>
#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include <holoscan/core/compile.hpp>
#include <holoscan/core/errors.hpp>
#include <holoscan/core/graph.hpp>
#include <holoscan/time/realtime_clock.hpp>

#include "sipl_capture_op/sipl_frame_output.hpp"
// clang-format on

namespace {
namespace hs = holoscan;
namespace camera = holoscan::camera;

// Exercises the actual SIPL storage declaration without linking NvSIPL or opening a camera.
class FrameSource final : public hs::Operator<> {
 public:
  explicit FrameSource(std::optional<hs::schema::ImageEncoding> encoding) : encoding_(encoding) {}
  hs::Output<hs::schema::ImageT> frame;
  void setup(hs::OperatorSpec& spec) override {
    auto& output = spec.output(frame, "frame");
    output.produces_tensor(camera::sipl_frame_output_spec(hs::MemoryKind::kHost, encoding_));
    if (encoding_) {
      output.produces_field(hs::schema::ImageFields::encoding, {*encoding_});
    } else {
      output.produces_field(
          hs::schema::ImageFields::encoding,
          std::span<const hs::schema::ImageEncoding>{camera::kSiplFrameEncodings});
    }
  }
  hs::Contract contract() const override {
    hs::Contract result;
    result.trigger(hs::OnClock{.period = std::chrono::milliseconds{1}});
    return result;
  }
  hs::expected<void, hs::Error> compute(hs::ExecutionContext&) override { return {}; }

 private:
  std::optional<hs::schema::ImageEncoding> encoding_;
};

// Requires the flat byte carrier or padded byte rows used by a configured capture mode.
class FrameSink final : public hs::Operator<> {
 public:
  explicit FrameSink(bool fixed, bool packed,
                     std::optional<hs::schema::ImageEncoding> encoding = std::nullopt)
      : fixed_(fixed), packed_(packed), encoding_(encoding) {}
  hs::Input<hs::schema::ImageT> frame;
  void setup(hs::OperatorSpec& spec) override {
    hs::TensorInputSpec requirement{
        .representation = {.memory_kind = hs::MemoryKind::kHost, .dtype = hs::dtype::kUInt8},
    };
    if (fixed_) {
      requirement.representation.rank = packed_ ? 2U : 1U;
    } else {
      requirement.ranks = {1U, 2U};
    }
    auto& input = spec.input(frame, "frame");
    input.expects_tensor(requirement);
    if (encoding_) input.expects_field(hs::schema::ImageFields::encoding, {*encoding_});
  }
  hs::Contract contract() const override {
    hs::Contract result;
    result.trigger(hs::OnEach{frame});
    return result;
  }
  hs::expected<void, hs::Error> compute(hs::ExecutionContext&) override { return {}; }

 private:
  bool fixed_;
  bool packed_;
  std::optional<hs::schema::ImageEncoding> encoding_;
};
}  // namespace

TEST(SIPLFrameContract, ProvesBothRanksAndEveryFixedFormatWithoutBspDependencies) {
  for (const auto encoding :
       {std::optional<hs::schema::ImageEncoding>{}, std::optional{hs::schema::ImageEncoding_NV12},
        std::optional{hs::schema::ImageEncoding_CUSTOM},
        std::optional{hs::schema::ImageEncoding_YUYV},
        std::optional{hs::schema::ImageEncoding_UYVY}}) {
    // Key setup: real SIPL storage contract -> exact configured rank or the complete rank family.
    hs::Graph graph{"sipl-frame-contract"};
    const auto source = graph.op<FrameSource>("source", encoding);
    const bool packed = encoding && (*encoding == hs::schema::ImageEncoding_YUYV ||
                                     *encoding == hs::schema::ImageEncoding_UYVY);
    const auto sink = graph.op<FrameSink>("sink", encoding.has_value(), packed, encoding);
    graph.add_flow(source->frame, sink->frame);
    graph.set_default_clock(graph.add_clock<hs::RealtimeClock>("clock"));
    hs::CompileOptions options;
    options.missing_tensor_evidence = hs::MissingEvidencePolicy::kReject;
    const auto plan = hs::compile(graph, std::move(options));
    // Key assertion: the default is exactly ranks 1 or 2; fixed encodings prove their exact rank.
    EXPECT_TRUE(plan.ok()) << plan.json();

    if (encoding) {
      // Key setup: the same fixed source connected to the opposite flat/packed rank requirement.
      hs::Graph mismatch{"sipl-frame-rank-mismatch"};
      const auto wrong_source = mismatch.op<FrameSource>("source", encoding);
      const auto wrong_sink = mismatch.op<FrameSink>("sink", true, !packed, encoding);
      mismatch.set_default_clock(mismatch.add_clock<hs::RealtimeClock>("clock"));
      // Key assertion: known rank conflicts reject at composition, before compile() can run.
      try {
        mismatch.add_flow(wrong_source->frame, wrong_sink->frame);
        FAIL() << "An incompatible fixed rank was accepted";
      } catch (const hs::RuntimeError& error) {
        const auto detail = hs::make_error(error);
        EXPECT_EQ(detail.code, hs::ErrorCode::kIncompatible);
        EXPECT_TRUE(detail.message.starts_with("GRAPH_TENSOR_LAYOUT_EDGE_CONFLICT"))
            << detail.message;
      }

      // A matching application claim composes; a disjoint one must leave the facts intact.
      graph.configure(source->frame).produces_field(hs::schema::ImageFields::encoding, {*encoding});
      const auto conflicting = *encoding == hs::schema::ImageEncoding_NV12
                                   ? hs::schema::ImageEncoding_CUSTOM
                                   : hs::schema::ImageEncoding_NV12;
      try {
        graph.configure(source->frame)
            .produces_field(hs::schema::ImageFields::encoding, {conflicting});
        FAIL() << "A disjoint encoding override was accepted";
      } catch (const hs::RuntimeError& error) {
        const auto detail = hs::make_error(error);
        EXPECT_EQ(detail.code, hs::ErrorCode::kIncompatible);
        EXPECT_TRUE(detail.message.starts_with("GRAPH_FIELD_OVERRIDE_CONFLICT")) << detail.message;
      }
      hs::CompileOptions strict;
      strict.missing_tensor_evidence = hs::MissingEvidencePolicy::kReject;
      strict.missing_field_evidence = hs::MissingEvidencePolicy::kReject;
      const auto unchanged = hs::compile(graph, std::move(strict));
      EXPECT_TRUE(unchanged.ok()) << unchanged.json();
    }
  }
}

TEST(SIPLFrameContract, SelectsEncodingForEverySensorFormatAndRawMode) {
  using Format = camera::SIPLPixelFormat;
  struct Case {
    Format format;
    bool raw_output;
    hs::schema::ImageEncoding expected;
  };
  // Key setup: RAW sensors may use the ISP; packed-YUV sensors always bypass it.
  constexpr std::array cases{
      Case{Format::kRaw10, false, hs::schema::ImageEncoding_NV12},
      Case{Format::kRaw10, true, hs::schema::ImageEncoding_CUSTOM},
      Case{Format::kRaw12, false, hs::schema::ImageEncoding_NV12},
      Case{Format::kRaw12, true, hs::schema::ImageEncoding_CUSTOM},
      Case{Format::kUYVY, false, hs::schema::ImageEncoding_UYVY},
      Case{Format::kUYVY, true, hs::schema::ImageEncoding_UYVY},
      Case{Format::kYUYV, false, hs::schema::ImageEncoding_YUYV},
      Case{Format::kYUYV, true, hs::schema::ImageEncoding_YUYV},
  };
  for (const auto& entry : cases) {
    SCOPED_TRACE(::testing::Message{} << "format=" << static_cast<int>(entry.format)
                                      << " raw_output=" << entry.raw_output);
    const auto encoding = camera::sipl_frame_encoding(entry.format, entry.raw_output);
    // Key assertion: Discover and the player select the same supported contract for every mode.
    EXPECT_EQ(encoding, entry.expected);
    EXPECT_TRUE(camera::sipl_frame_encoding_supported(encoding));
  }
  // CUSTOM is the expected raw contract, not an implementation of RAW12 capture/unpacking.
}

TEST(SIPLFrameContract, DefaultFamilyRejectsNv12OnlyReaderAndNamesExtraEncodings) {
  // Key setup: keep both ranks accepted so only the narrower encoding requirement conflicts.
  hs::Graph graph{"sipl-default-family-nv12-reader"};
  const auto source = graph.op<FrameSource>("source", std::optional<hs::schema::ImageEncoding>{});
  const auto sink =
      graph.op<FrameSink>("sink", false, false, std::optional{hs::schema::ImageEncoding_NV12});
  graph.set_default_clock(graph.add_clock<hs::RealtimeClock>("clock"));
  // Key assertion: NV12 cannot accept the entire default family; the diagnostic explains why.
  try {
    graph.add_flow(source->frame, sink->frame);
    FAIL() << "The default encoding family connected to an NV12-only reader";
  } catch (const hs::RuntimeError& error) {
    const auto detail = hs::make_error(error);
    EXPECT_EQ(detail.code, hs::ErrorCode::kIncompatible);
    const auto& message = detail.message;
    EXPECT_NE(message.find("GRAPH_FIELD_EDGE_CONFLICT"), std::string::npos);
    for (const auto* encoding : {"CUSTOM", "YUYV", "UYVY"}) {
      EXPECT_NE(message.find(encoding), std::string::npos) << message;
    }
    EXPECT_NE(message.find("required=NV12"), std::string::npos) << message;
  }
}

TEST(SIPLFrameContract, RejectsEncodingsOutsideTheCaptureFamily) {
  EXPECT_FALSE(camera::sipl_frame_encoding_supported(hs::schema::ImageEncoding_RGB8));
  EXPECT_FALSE(camera::sipl_frame_encoding_supported(hs::schema::ImageEncoding_I420));
  EXPECT_FALSE(camera::sipl_frame_encoding_supported(hs::schema::ImageEncoding_BAYER_RGGB));
}
