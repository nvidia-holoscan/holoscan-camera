# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0

"""Opt-in capture test for a camera supporting 640x480 YUYV at 30 FPS."""

import os

import pytest

import holoscan as hs
from holoscan.schema import Image
from holoscan.schema.image import ImageEncoding
from holoscan_camera.operators import V4l2CaptureOp

DEVICE = os.environ.get("HOLOSCAN_CAMERA_TEST_DEVICE")
pytestmark = pytest.mark.skipif(
    not DEVICE, reason="Set HOLOSCAN_CAMERA_TEST_DEVICE to enable live camera capture"
)


def assert_capture_clock_domain(clock_ids):
    """Check the capture clock of each frame against the activation clock it reached.

    ``clock_ids`` holds ``(source_clock_id, activation_clock_id)`` per frame. A device that
    does not stamp start-of-exposure on CLOCK_MONOTONIC never carries a capture time, so the
    check applies only when some frame does.
    """
    if not any(source for source, _ in clock_ids):
        pytest.skip(
            "The camera does not report start-of-exposure CLOCK_MONOTONIC timestamps"
        )
    # Key assertion: the clock is primed before the first frame, in the activation clock's domain.
    assert clock_ids[0][0] != 0
    assert all(source == activation for source, activation in clock_ids if source)


def make_clock_recorder(clock_ids, frames):
    """Return a sink recording each frame's capture and activation clocks, then completing."""

    class RecordClockDomains(hs.Operator):
        image = hs.Input("image", Image)

        def setup(self, spec):
            spec.input(self.image)

        def contract(self):
            return hs.Contract().trigger(hs.OnEach(self.image))

        def compute(self, context):
            metadata = self.image.receive().metadata
            clock_ids.append((metadata.source_clock_id, context.clock().id))
            if len(clock_ids) >= frames:
                context.request_completion()

    return RecordClockDomains


def test_capture_tensor_access_and_camera_release():
    import numpy as np

    attempts = []
    # Repeat in one process to exercise native shutdown and reopening the device.
    for attempt in range(2):
        sequences = []
        clock_ids = []
        attempts.append(clock_ids)

        class InspectFrames(hs.Operator):
            image = hs.Input("image", Image)

            def setup(self, spec):
                spec.input(self.image)

            def contract(self):
                return hs.Contract().trigger(hs.OnEach(self.image))

            def compute(self, context):
                sample = self.image.receive()
                clock_ids.append((sample.metadata.source_clock_id, context.clock().id))
                image = sample.data
                assert (image.width, image.height) == (640, 480)
                assert image.encoding == ImageEncoding.YUYV
                assert image.header.frame_id == "python_test_camera"
                pixels = np.from_dlpack(image.data)
                assert pixels.shape == (480, 1280)
                assert pixels.dtype == np.uint8
                assert pixels.nbytes == 614400
                # Read the backing memory while the received image owns the tensor.
                assert np.array_equal(pixels.copy(), pixels)
                sequences.append(image.header.device_sequence)
                if len(sequences) >= 60:
                    context.request_completion()

        graph = hs.Graph(
            f"v4l2-python-hardware-{attempt}", default_clock=hs.RealtimeClock
        )
        camera = graph.op(
            V4l2CaptureOp,
            "camera",
            device=DEVICE,
            width=640,
            height=480,
            fps=30,
            frame_id="python_test_camera",
            memory_kind="host",
        )
        consumer = graph.op(InspectFrames, "inspect")
        graph.add_flow(camera.frame, consumer.image)
        plan = hs.compile(graph)
        assert plan.ok, plan.json()
        with hs.run_async(plan) as session:
            assert session.wait(timeout=20.0), (
                "Capture did not finish within 20 seconds"
            )
            assert not session.diagnostics, session.diagnostics
            assert session.termination == hs.RunTermination.REQUESTED_COMPLETED
        assert len(sequences) == 60
        assert all(
            current > previous for previous, current in zip(sequences, sequences[1:])
        )
    # Each run reopens the device, so each must prime again before its first frame.
    for clock_ids in attempts:
        assert_capture_clock_domain(clock_ids)


def test_embedded_camera_stamps_frames_in_the_activation_clock_domain():
    """A child Graph's own default clock must not become the capture-time domain."""
    # Key setup: the camera and its sink live in a child Graph that declares its own default
    # clock, separate from the root's. kWarmUp resolves the child clock, while activations
    # receive the root clock.
    #
    #   root[RealtimeClock] ⊃ child[child-clock]: camera --Image--> record
    clock_ids = []
    RecordClockDomains = make_clock_recorder(clock_ids, frames=30)

    class CameraGraph(hs.Graph):
        def compose(self):
            self.set_default_clock(self.add_clock(hs.RealtimeClock, "child-clock"))
            camera = self.op(
                V4l2CaptureOp,
                "camera",
                device=DEVICE,
                width=640,
                height=480,
                fps=30,
                frame_id="python_test_camera",
                memory_kind="host",
            )
            record = self.op(RecordClockDomains, "record")
            self.add_flow(camera.frame, record.image)

    graph = hs.Graph("v4l2-python-embedded-clock", default_clock=hs.RealtimeClock)
    graph.embed(CameraGraph, "child")
    plan = hs.compile(graph)
    assert plan.ok, plan.json()
    with hs.run_async(plan) as session:
        assert session.wait(timeout=20.0), "Capture did not finish within 20 seconds"
        assert not session.diagnostics, session.diagnostics
        assert session.termination == hs.RunTermination.REQUESTED_COMPLETED
    assert len(clock_ids) == 30
    assert_capture_clock_domain(clock_ids)
