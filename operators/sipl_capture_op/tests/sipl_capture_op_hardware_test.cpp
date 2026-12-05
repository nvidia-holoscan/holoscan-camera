// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
// Integration tests for SIPLCaptureOp requiring a connected SIPL camera.
//
// All tests skip automatically when the required environment variables are not set:
//
//   SIPL_CAMERA_CONFIG   SIPL camera configuration name (e.g. "ov2311_raw", "imx274_raw").
//                        Must match a config known to the SIPL camera database, or a name
//                        defined inside the JSON file given by SIPL_JSON_CONFIG.
//   SIPL_JSON_CONFIG     Optional path to a vendor JSON platform config file.  When set the
//                        camera database is extended with the configs defined in that file.
//   SIPL_CAMERA_INDEX    Zero-based camera index within the rig (default: 0).
//   SIPL_CUDA_DEVICE     CUDA device index for NvSci buffer import (default: 0).
//   SIPL_RAW_OUTPUT      Set to 0 to use ISP output for RAW sensors (default: 1).
//
// Run with hardware and a built-in config:
//   SIPL_CAMERA_CONFIG=ov2311_raw ctest -L hardware
//
// Run with a vendor JSON platform config:
//   SIPL_CAMERA_CONFIG=<name_in_json> SIPL_JSON_CONFIG=/path/to/config.json ctest -L hardware

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <holoscan/core/compile.hpp>
#include <holoscan/core/connection_options.hpp>
#include <holoscan/core/errors.hpp>
#include <holoscan/core/execution_context.hpp>
#include <holoscan/core/graph.hpp>
#include <holoscan/core/operator.hpp>
#include <holoscan/core/operator_spec.hpp>
#include <holoscan/core/run.hpp>
#include <holoscan/core/run_session.hpp>
#include <holoscan/core/sample.hpp>
#include <holoscan/core/temporal_contract.hpp>
#include <holoscan/sensor_io/image_metadata.hpp>
#include <holoscan/time/realtime_clock.hpp>

#include <sipl_capture_op/sipl_capture_op.hpp>
#include <sipl_capture_op/sipl_capture_service.hpp>
#include <sipl_capture_op/tsc_to_ns.hpp>

namespace mm = holoscan::camera;

// ---------------------------------------------------------------------------
// Shared results — written by sink operators, read by the test.
// ---------------------------------------------------------------------------

struct SIPLTestResults {
  std::atomic<int> frames{ 0 };
  std::atomic<int> sensor_data_records{ 0 };
  std::atomic<int> invalid_capture_times{ 0 };

  std::atomic<bool> done{ false };
  std::mutex mutex;
  std::condition_variable cv;
  int expect_frames{ 5 };

  // Called by both sink ops after incrementing their own counter. frame and sensor_data are
  // emitted together per-frame but travel to these two independently-scheduled consumers over
  // separate queues, so one can lag the other; only declaring done once both have reached
  // expect_frames avoids a spurious failure in ReceivesFramesOnBothPorts's lock-step assertion
  // from tearing the session down while sensor_data_sink still has a frame left to process.
  void maybe_finish() {
    if (frames.load() >= expect_frames && sensor_data_records.load() >= expect_frames) {
      done = true;
      cv.notify_all();
    }
  }

  bool wait(std::chrono::seconds timeout) {
    std::unique_lock<std::mutex> lock(mutex);
    return cv.wait_for(lock, timeout, [this] { return done.load(); });
  }
};

// ---------------------------------------------------------------------------
// Sink operators — one per SIPLCaptureOp output port.
// ---------------------------------------------------------------------------

struct FrameSinkParams {
  std::shared_ptr<SIPLTestResults> results;
};

class FrameSinkOp final : public holoscan::Operator<FrameSinkParams> {
 public:
  holoscan::Input<holoscan::schema::ImageT> input;

  void setup(holoscan::OperatorSpec& spec) override {
    spec.input(input, "input").queue_depth(4U);
  }

  [[nodiscard]] holoscan::Contract contract() const override {
    holoscan::Contract c;
    c.trigger(holoscan::OnEach{ input });
    return c;
  }

  [[nodiscard]] holoscan::expected<void, holoscan::Error> compute(
      holoscan::ExecutionContext&) override {
    auto sample = input.receive();
    if (!sample) {
      return holoscan::make_unexpected(std::move(sample).error());
    }
    auto& r = *params().results;
    if (!sample->data.header ||
        sample->data.header->capture_timestamp_ns != sample->metadata.capture_timestamp_ns ||
        !sample->metadata.source_clock_id.valid()) {
      r.invalid_capture_times++;
    }
    r.frames++;
    r.maybe_finish();
    return {};
  }
};

struct SensorDataSinkParams {
  std::shared_ptr<SIPLTestResults> results;
};

class SensorDataSinkOp final : public holoscan::Operator<SensorDataSinkParams> {
 public:
  holoscan::Input<mm::SIPLFrameMetadataT> input;

  void setup(holoscan::OperatorSpec& spec) override {
    spec.input(input, "input").queue_depth(4U);
  }

  [[nodiscard]] holoscan::Contract contract() const override {
    holoscan::Contract c;
    c.trigger(holoscan::OnEach{ input });
    return c;
  }

  [[nodiscard]] holoscan::expected<void, holoscan::Error> compute(
      holoscan::ExecutionContext& context) override {
    auto sample = input.receive();
    if (!sample) {
      return holoscan::make_unexpected(std::move(sample).error());
    }
    auto& r = *params().results;
    r.sensor_data_records++;
#if defined(__aarch64__)
    if (sample->data.hsb_valid) {
      timespec before{}, after{};
      const auto before_ok = clock_gettime(CLOCK_REALTIME, &before) == 0;
      const auto now = context.clock().now();
      const auto after_ok = clock_gettime(CLOCK_REALTIME, &after) == 0;
      const auto& m = sample->data;
      const auto capture =
          static_cast<std::int64_t>(m.hsb_timestamp_s) * 1'000'000'000 + m.hsb_timestamp_ns;
      const auto before_ns =
          static_cast<std::int64_t>(before.tv_sec) * 1'000'000'000 + before.tv_nsec;
      const auto after_ns = static_cast<std::int64_t>(after.tv_sec) * 1'000'000'000 + after.tv_nsec;
      if (!before_ok || !after_ok || !now || !sample->metadata.source_clock_id.valid() ||
          sample->metadata.capture_timestamp_ns <
              now->timestamp_ns - (after_ns - capture) - 1'000'000 ||
          sample->metadata.capture_timestamp_ns >
              now->timestamp_ns - (before_ns - capture) + 1'000'000) {
        r.invalid_capture_times++;
      }
    } else {
      const auto raw_end = sample->data.frame_capture_end_tsc;
      std::uint64_t before{}, after{}, frequency{};
      asm volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
      asm volatile("mrs %0, cntvct_el0" : "=r"(before));
      const auto now = context.clock().now();
      asm volatile("mrs %0, cntvct_el0" : "=r"(after));
      if (!now || !sample->metadata.source_clock_id.valid() || raw_end == 0U || frequency == 0U) {
        r.invalid_capture_times++;
      } else {
        const auto end_ns = mm::tsc_to_ns(raw_end, frequency);
        const auto earliest = now->timestamp_ns - (mm::tsc_to_ns(after, frequency) - end_ns);
        const auto latest = now->timestamp_ns - (mm::tsc_to_ns(before, frequency) - end_ns);
        constexpr std::int64_t kClockMarginNs = 1'000'000;
        const auto captured = sample->metadata.capture_timestamp_ns;
        if (captured < earliest - kClockMarginNs || captured > latest + kClockMarginNs) {
          r.invalid_capture_times++;
        }
      }
    }
#else
    (void)context;
#endif
    r.maybe_finish();
    return {};
  }
};

// ---------------------------------------------------------------------------
// Test fixture
// ---------------------------------------------------------------------------

class SIPLCaptureOpHardwareTest : public ::testing::Test {
 protected:
  static constexpr int kFramesToVerify = 5;
  static constexpr std::chrono::seconds kTimeout{ 30 };

  std::string camera_config;
  std::string json_config;
  std::uint32_t camera_index{ 0 };
  std::int32_t cuda_device{ 0 };
  bool raw_output{ true };

  void SetUp() override {
    const char* cfg = std::getenv("SIPL_CAMERA_CONFIG");
    if (!cfg || cfg[0] == '\0') {
      GTEST_SKIP() << "Set SIPL_CAMERA_CONFIG to run hardware tests "
                   << "(e.g. SIPL_CAMERA_CONFIG=ov2311_raw)";
    }
    camera_config = cfg;

    if (const char* json = std::getenv("SIPL_JSON_CONFIG")) {
      json_config = json;
    }
    if (const char* idx = std::getenv("SIPL_CAMERA_INDEX")) {
      camera_index = static_cast<std::uint32_t>(std::atoi(idx));
    }
    if (const char* dev = std::getenv("SIPL_CUDA_DEVICE")) {
      cuda_device = static_cast<std::int32_t>(std::atoi(dev));
    }
    if (const char* raw = std::getenv("SIPL_RAW_OUTPUT")) {
      raw_output = std::string(raw) != "0";
    }
  }

  void verify_repeated_arm_restart(holoscan::MemoryKind memory_kind);

  [[nodiscard]] std::shared_ptr<mm::SIPLCaptureService> make_service() const {
    return std::make_shared<mm::SIPLCaptureService>(
        camera_config,
        json_config,
        raw_output,
        /*capture_queue_depth=*/4U,
        /*nito_base_path=*/"/var/nvidia/nvcam/settings/sipl",
        mm::SIPLCaptureService::kDefaultTimeoutUs,
        cuda_device);
  }
};

// ---------------------------------------------------------------------------
// Graph validation — both ports wired, no streaming.
// ---------------------------------------------------------------------------

TEST_F(SIPLCaptureOpHardwareTest, GraphCompilationSucceedsWithAllPorts) {
  auto service = make_service();

  holoscan::Graph graph{ "sipl_all_ports_validation" };

  auto camera = graph.op<mm::SIPLCaptureOp>("camera", service, camera_index);

  // nullptr results are safe here: compile() validates topology only, compute() never runs.
  auto frame_sink = graph.op<FrameSinkOp>("frame_sink");
  frame_sink.set_params(FrameSinkParams{ .results = nullptr });

  auto sensor_data_sink = graph.op<SensorDataSinkOp>("sensor_data_sink");
  sensor_data_sink.set_params(SensorDataSinkParams{ .results = nullptr });

  graph.add_flow(camera->frame, frame_sink->input);
  graph.add_flow(camera->sensor_data, sensor_data_sink->input,
      holoscan::ConnectionOptions{ .queue_depth = 4U });

  graph.set_default_clock(graph.add_clock<holoscan::RealtimeClock>("clock"));

  holoscan::CompileOptions compile_opts;
  compile_opts.deployment.bind_tensor_output_device(holoscan::TensorOutputDevicePlacement{
      .operator_path = "camera",
      .output_port = "frame",
      .device = holoscan::DeviceId{.value = cuda_device},
  });
  const auto plan = holoscan::compile(graph, std::move(compile_opts));
  EXPECT_TRUE(plan.ok()) << "Graph compilation failed:\n" << plan.json();
}

// ---------------------------------------------------------------------------
// Graph validation — kHost placement, no device binding.
// ---------------------------------------------------------------------------
//
// The device binding is REQUIRED for kCudaDevice and REFUSED for the two host kinds (see
// SIPLCaptureOp's memory_kind constructor parameter); this is the negative half of that pairing,
// exercised by simply not calling bind_tensor_output_device at all.

TEST_F(SIPLCaptureOpHardwareTest, GraphCompilationSucceedsWithHostPlacement) {
  auto service = make_service();

  holoscan::Graph graph{ "sipl_host_placement_validation" };

  auto camera = graph.op<mm::SIPLCaptureOp>(
      "camera", service, camera_index, holoscan::MemoryKind::kHost);

  auto frame_sink = graph.op<FrameSinkOp>("frame_sink");
  frame_sink.set_params(FrameSinkParams{ .results = nullptr });

  auto sensor_data_sink = graph.op<SensorDataSinkOp>("sensor_data_sink");
  sensor_data_sink.set_params(SensorDataSinkParams{ .results = nullptr });

  graph.add_flow(camera->frame, frame_sink->input);
  graph.add_flow(camera->sensor_data, sensor_data_sink->input,
      holoscan::ConnectionOptions{ .queue_depth = 4U });

  graph.set_default_clock(graph.add_clock<holoscan::RealtimeClock>("clock"));

  const auto plan = holoscan::compile(graph, holoscan::CompileOptions{});
  EXPECT_TRUE(plan.ok()) << "Graph compilation failed:\n" << plan.json();
}

// ---------------------------------------------------------------------------
// Live streaming — frames arrive on both ports.
// ---------------------------------------------------------------------------

TEST_F(SIPLCaptureOpHardwareTest, ReceivesFramesOnBothPorts) {
  auto service = make_service();
  auto results = std::make_shared<SIPLTestResults>();
  results->expect_frames = kFramesToVerify;

  holoscan::Graph graph{ "sipl_streaming_test" };

  auto camera = graph.op<mm::SIPLCaptureOp>("camera", service, camera_index);

  auto frame_sink = graph.op<FrameSinkOp>("frame_sink");
  frame_sink.set_params(FrameSinkParams{ .results = results });

  auto sensor_data_sink = graph.op<SensorDataSinkOp>("sensor_data_sink");
  sensor_data_sink.set_params(SensorDataSinkParams{ .results = results });

  graph.add_flow(camera->frame, frame_sink->input);
  graph.add_flow(camera->sensor_data, sensor_data_sink->input,
      holoscan::ConnectionOptions{ .queue_depth = 4U });

  graph.set_default_clock(graph.add_clock<holoscan::RealtimeClock>("clock"));

  holoscan::CompileOptions compile_opts;
  compile_opts.deployment.bind_tensor_output_device(holoscan::TensorOutputDevicePlacement{
      .operator_path = "camera",
      .output_port = "frame",
      .device = holoscan::DeviceId{.value = cuda_device},
  });
  const auto plan = holoscan::compile(graph, std::move(compile_opts));
  ASSERT_TRUE(plan.ok()) << "Graph compilation failed:\n" << plan.json();

  auto session = holoscan::run_async(plan);
  const bool got_frames = results->wait(kTimeout);
  session.request_stop();
  session.wait();

  EXPECT_TRUE(got_frames)
      << "Timed out after " << kTimeout.count() << "s. "
      << "Received " << results->frames.load() << "/" << kFramesToVerify << " frames.";

  // frame and sensor_data are emitted in lock-step every compute().
  EXPECT_EQ(results->sensor_data_records.load(), results->frames.load())
      << "sensor_data port must emit once per frame";
  EXPECT_EQ(results->invalid_capture_times.load(), 0)
      << "image header and both sample envelopes must use the selected projected capture time";
}

// ---------------------------------------------------------------------------
// on_discover rejects out-of-range camera_index before streaming begins.
// ---------------------------------------------------------------------------

TEST_F(SIPLCaptureOpHardwareTest, OnDiscoverRejectsOutOfRangeCameraIndex) {
  auto service = make_service();

  // Force an obviously invalid index — well beyond any realistic rig size.
  constexpr std::uint32_t kBadIndex = 999U;

  holoscan::Graph graph{ "sipl_discover_reject_test" };

  auto camera = graph.op<mm::SIPLCaptureOp>("camera", service, kBadIndex);

  // Wire a minimal sink so the graph compiles.
  auto frame_sink = graph.op<FrameSinkOp>("frame_sink");
  frame_sink.set_params(FrameSinkParams{ .results = nullptr });
  graph.add_flow(camera->frame, frame_sink->input);

  graph.set_default_clock(graph.add_clock<holoscan::RealtimeClock>("clock"));

  // Compilation validates topology only; on_discover is a runtime lifecycle stage.
  holoscan::CompileOptions compile_opts;
  compile_opts.deployment.bind_tensor_output_device(holoscan::TensorOutputDevicePlacement{
      .operator_path = "camera",
      .output_port = "frame",
      .device = holoscan::DeviceId{.value = cuda_device},
  });
  const auto plan = holoscan::compile(graph, std::move(compile_opts));
  ASSERT_TRUE(plan.ok()) << "Graph compilation should succeed regardless of camera_index";

  // on_discover runs before streaming starts. When it returns kFatalFailure the runtime
  // stops the graph on its own. Poll until it stops or the deadline is reached.
  auto session = holoscan::run_async(plan);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (session.is_running() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  const bool still_running = session.is_running();
  session.request_stop();
  session.wait();

  // A valid camera_index would stream indefinitely; a bad one must stop by itself.
  EXPECT_FALSE(still_running)
      << "Session should have stopped after on_discover rejected camera_index " << kBadIndex;
}

void SIPLCaptureOpHardwareTest::verify_repeated_arm_restart(holoscan::MemoryKind memory_kind) {
  auto service = make_service();
  auto results = std::make_shared<SIPLTestResults>();
  holoscan::Graph graph{"sipl_same_operator_restart"};
  auto camera = graph.op<mm::SIPLCaptureOp>("camera", service, camera_index, memory_kind);
  auto frames = graph.op<FrameSinkOp>("frames");
  frames.set_params(FrameSinkParams{.results = results});
  auto metadata = graph.op<SensorDataSinkOp>("metadata");
  metadata.set_params(SensorDataSinkParams{.results = results});
  graph.add_flow(camera->frame, frames->input);
  graph.add_flow(camera->sensor_data, metadata->input);
  graph.set_default_clock(graph.add_clock<holoscan::RealtimeClock>("clock"));
  graph.lifecycle().allow_external_restart(camera);

  holoscan::CompileOptions options;
  options.lifecycle_transactions = holoscan::LifecycleTransactionOptions{
      .max_pending_requests = 8U,
      .max_pending_transactions = 8U,
      .max_receipts = 64U,
      .max_fenced_operators = 16U,
      .max_candidate_generations = 16U,
      .max_events = 512U,
      .max_audit_records = 256U,
      .max_quiesce_records = 64U,
      .max_rollback_records = 64U,
  };
  if (memory_kind == holoscan::MemoryKind::kCudaDevice) {
    options.deployment.bind_tensor_output_device(holoscan::TensorOutputDevicePlacement{
        .operator_path = "camera", .output_port = "frame",
        .device = holoscan::DeviceId{.value = cuda_device},
    });
  }
  const auto plan = holoscan::compile(graph, std::move(options));
  ASSERT_TRUE(plan.ok()) << plan.json();
  holoscan::OperatorRef plan_target{};
  for (const auto& target : plan.lifecycle_restart_targets()) {
    if (target.external_control_allowed) plan_target = target.target;
  }
  ASSERT_TRUE(plan_target.valid());

  // One RunSession is essential: separate run_async calls create new operator instances.
  auto session = holoscan::run_async(plan);
  const auto wait_until = [&](const auto& ready) {
    const auto deadline = std::chrono::steady_clock::now() + kTimeout;
    while (session.is_running() && std::chrono::steady_clock::now() < deadline) {
      if (ready()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return false;
  };
  const auto wait_for_more_frames = [&] {
    const int expected_frames = results->frames.load() + kFramesToVerify;
    const int expected_metadata = results->sensor_data_records.load() + kFramesToVerify;
    return wait_until([&] {
      return results->frames.load() >= expected_frames &&
             results->sensor_data_records.load() >= expected_metadata;
    });
  };
  ASSERT_TRUE(wait_for_more_frames());
  auto target = session.operator_ref(plan_target);
  ASSERT_TRUE(target) << target.error().message;
  const std::array targets{*target};
  const std::array stages{holoscan::LifecycleStage::kArm};
  auto control = session.lifecycle_control({targets, stages});
  ASSERT_TRUE(control) << control.error().message;
  for (int cycle = 0; cycle < 2; ++cycle) {
    SCOPED_TRACE(cycle);
    auto receipt = control->request_restart(*target, {.from_stage = holoscan::LifecycleStage::kArm});
    ASSERT_TRUE(receipt) << receipt.error().message;
    ASSERT_TRUE(wait_until([&] {
      auto state = control->inspect(*receipt);
      return state && state->state == holoscan::LifecycleTransactionState::kPublished;
    })) << "Restart did not publish a new lifecycle epoch";
    ASSERT_TRUE(wait_for_more_frames()) << "Restart completed without resuming both outputs";
  }
  session.request_stop();
  session.wait();
  EXPECT_EQ(results->invalid_capture_times.load(), 0);
}

TEST_F(SIPLCaptureOpHardwareTest, SameOperatorResumesHostFramesAfterRepeatedArmRestart) {
  verify_repeated_arm_restart(holoscan::MemoryKind::kHost);
}

TEST_F(SIPLCaptureOpHardwareTest, SameOperatorResumesDeviceFramesAfterRepeatedArmRestart) {
  verify_repeated_arm_restart(holoscan::MemoryKind::kCudaDevice);
}
