# SIPL capture operator

## SDK 5.1 port contracts

The default frame contract admits NV12, CUSTOM RAW10, YUYV and UYVY, with
uint8 rank-one or rank-two storage, configured placement, and a 64 MiB span
limit. RAW10/NV12 have flat backing; packed YUV has byte rows and may carry
row padding. The operator checks the span before requesting a tensor loan.

### Migrating existing SIPL graphs

**Source-compatibility break:** a graph that compiled with SDK 5.0 can now fail
at `add_flow()` with `GRAPH_FIELD_EDGE_CONFLICT`. A default `SIPLCaptureOp`
promises NV12, CUSTOM, YUYV or UYVY, so a reader accepting fewer encodings
cannot connect. This includes NV12-only readers such as `Nv12ToRgbOp`, a
Holoviz NV12 layer or an input declaring `expects_field(encoding, {NV12})`,
and CUSTOM-only readers such as `Raw10UnpackOp`. The default rank family
`{1, 2}` also conflicts with an exactly rank-one Tensor requirement. These
graphs need source changes, not just a rebuild.

Select the actual camera format with immutable `frame_encoding` before adding
flows. For an existing `graph` and `service` configured to deliver NV12:

```cpp
auto camera = graph.op<holoscan::camera::SIPLCaptureOp>(
    "camera", service, 0U, holoscan::MemoryKind::kCudaDevice,
    holoscan::schema::ImageEncoding_NV12);
```

```python
from holoscan_camera.operators import SIPLCaptureOp

camera = graph.op(
    SIPLCaptureOp, "camera", service=service, camera_index=0,
    frame_encoding="nv12",
)
```

NV12 selection narrows the encoding and backing rank to one. For RAW10 and
`Raw10UnpackOp`, pass `holoscan::schema::ImageEncoding_CUSTOM` in C++ or
`frame_encoding="raw10"` in Python; this also selects rank one. Packed YUV
choices are `ImageEncoding_YUYV` / `"yuyv"` and `ImageEncoding_UYVY` / `"uyvy"`,
which select rank two. Retain the existing CUDA output-device binding when
using device storage.

The C++ selection is an optional `holoscan::schema::ImageEncoding` fifth
constructor argument. Omitting it, or using Python's default `"auto"`, retains
the full format family. Selection describes expected output; it does not
convert pixels or change the service's capture configuration. Discover checks
it against camera information, and compute checks acquired frames before
publication. Graph compilation and registry inspection still open no cameras.

Prefer `frame_encoding` when the configured camera must be checked during
Discover, before streaming starts. It also narrows encoding and Tensor rank
with one selection. For an application that already validates the camera mode,
SDK graph-level narrowing can express the same static requirements without
selecting the operator's Discover check. For an existing camera with the default
format family, an NV12 application can write:

```cpp
graph.configure(camera->frame)
    .produces_field(holoscan::schema::ImageFields::encoding,
                    {holoscan::schema::ImageEncoding_NV12})
    .produces_tensor(holoscan::TensorOutputSpec{.representation = {.rank = 1U}});
```

The SDK checks graph-level claims against published samples. Both mechanisms
compose: a graph override can restate or narrow a constructor-selected promise,
but requesting a different encoding is rejected as `GRAPH_FIELD_OVERRIDE_CONFLICT`.

`raw_output` alone does not select every sensor's encoding: native packed YUV
sensors bypass the ISP even in a mixed rig using NV12 for RAW sensors.
CUSTOM RAW10 uses NvSci packing, not typed Bayer pixels. Use `Raw10UnpackOp`
before a Bayer pixel-array consumer. Its CUDA output is contiguous uint16 HWC;
`Nv12ToRgbOp` produces contiguous uint8 RGB8 HWC. Python adapters require
rank-one CUDA uint8 inputs with matching CUSTOM or NV12 encoding at graph
composition/compilation. Their plane, dimension and pitch checks remain active
at runtime. Python's unpacker promises all four Bayer phases admitted by its
validated `bayer_encoding` string parameter; C++ promises its configured phase.

## Capture backend

Holoscan SDK 5.x camera capture operator for NvSIPL-managed cameras on
Jetson AGX Thor. Ported from Holoscan Sensor Bridge's `SIPLCaptureService`,
wired to HSDK5 lifecycle hooks, `holoscan::sensor_io` schemas, and a configurable
frame placement (host or CUDA-device). Requires matching NVIDIA NvSIPL
development headers (`NvSIPLCamera.hpp`) to build. No dependency on Holoscan Sensor Bridge,
with exceptions:

1. the SIPL driver stack may use HSB as one possible underlying driver, not
   directly exposed to `SIPLCaptureOp`;
2. SIPL frames from HSB inputs leak some HSB-specific metadata details. We
   handle these directly with static metadata details derived from the HSB
   project sources.

## Files

| File | Purpose |
| --- | --- |
| `sipl_capture_op.hpp` / `.cpp` | `SIPLCaptureOp` — one operator instance per camera |
| `sipl_capture_service.hpp` / `.cpp` | `SIPLCaptureService` — owns the NvSIPL pipeline; shared across cameras in a rig |
| `sipl_pixel_format.hpp` | `SIPLPixelFormat` enum with no Jetson/SIPL dependencies; `SIPLCaptureService::PixelFormat` retains its existing spelling and values through an alias |
| `sipl_frame_output.hpp` | Shared sensor-mode encoding selection, supported encoding family and Tensor storage contract; covered by portable tests |
| `sipl_compat.hpp` | SIPL API v1/v2 compatibility shims (`NVSIPL_API_MAJOR_VERSION`) — see [Supported versions](#supported-versions) |
| `hsb_frame_metadata.hpp` | Parses HSB metadata embedded in the frame buffer |
| `tsc_to_ns.hpp` | Converts the Tegra TSC tick counter to nanoseconds |
| `sipl_frame_metadata.fbs` | FlatBuffers schema for the `sensor_data` output port |
| `operator_catalog.hpp` / `.cpp` | Authoring-registry row through which the [Python bindings](#python) construct the operator |
| `sipl_capture_service_handle.hpp` / `.cpp` | The constructor-handle type that carries a `SIPLCaptureService` into `SIPLCaptureOp`'s registry row |
| `python/` | The Python facade and its committed stub, the provider's SIPL bindings, the CuPy converters (`holoscan_camera.operators.converters`), and the [Python guide](python/README.md) and tests |
| `tests/` | Unit tests (no camera needed) and hardware integration tests |

## Supported versions

The default environment supports Jetson AGX Thor with JetPack 7.2.1 / L4T R39.2
and SIPL API v2, the only supported SIPL platform in this release. IGX OS 2.0 /
L4T R38.5 source builds are experimental and not supported; they need an R38.5
IGX host with its matching SIPL development tree installed in advance. The
R38.5 host BSP supplies the runtime libraries through `nvidia-l4t-camera`, but
its APT repositories do not supply the SIPL development headers.

The container build's `L4T_VERSION` build-arg (see [`Dockerfile`](../../Dockerfile))
defaults to `39.2.0`, matching the JP7.2.1 target above. On R38.5, the wrapper
selects the host BSP version but the container intentionally skips the SIPL
download; R39 headers must not be used to build against an R38 runtime.

### IGX R38.5 host prerequisite

Complete this pre-step on the R38.5 IGX host before invoking
`./holoscan_camera` for a SIPL target:

```bash
curl -fLO \
  https://developer.nvidia.com/downloads/igx/v2.0/Jetson_SIPL_API_R38.5.0_aarch64.tbz2
sudo tar xjf Jetson_SIPL_API_R38.5.0_aarch64.tbz2 -C /
test -f /usr/src/jetson_sipl_api/sipl/include/NvSIPLCamera.hpp
```

The wrapper recognizes an R38.5 IGX host and mounts
`/usr/src/jetson_sipl_api` read-only at
`/opt/holoscan-camera/jetson_sipl_api` in the container for
explicit SIPL build, run, and test commands. CMake prefers this tree over
CLI 5's automatic host SIPL mount. If the archive is extracted
elsewhere, point the wrapper at the directory containing `sipl/`:

```bash
export HOLOSCAN_CAMERA_SIPL_SOURCE_DIR=/absolute/path/to/jetson_sipl_api
```

An explicitly set path must contain `sipl/include/NvSIPLCamera.hpp`; otherwise
the wrapper exits before starting the container. SIPL targets default off on
R38.5, so enable the required application or operator explicitly. V4L2-only
builds remain independent of this prerequisite.

## SIPLCaptureOp

| Port | Type | Description |
| --- | --- | --- |
| `frame` | `holoscan::schema::ImageT` | RAW10 (Bayer) or NV12 frame |
| `sensor_data` | `SIPLFrameMetadataT` | Per-frame TSC timestamps, sequence, HSB metadata when present |
| `health` | `holoscan::schema::AcquisitionHealthT` | Cumulative SDK acquisition health for the current stream: published, lost, dropped, degraded, invalid, regressions, timeouts |

The `health` port publishes once when each stream first has something to report,
then only after an anomaly. That is usually the first published frame, but an
acquired frame dropped before it, such as an HSB frame skipped before PTP lock,
publishes first. Counts reset, and `epoch` increments, when the stream restarts.
`dropped` counts acquired frames the operator discarded: an HSB frame skipped
before PTP lock, an exhausted tensor pool, or a full output queue. `lost` counts
gaps in the frame sequence. `timeouts` counts stalls longer than three frame
periods (at least 100 ms), one per expiry. The period is the shortest interval seen
between capture timestamps, because the frame rate comes from the platform
configuration. A stall is counted when the next frame arrives, since this operator
acquires in `compute()`. Only a frame whose device sequence follows the previous one
can end a stall: the service replaces a pending buffer when a newer frame completes,
so after a sequence gap a slow graph, not the camera, may explain the interval.
Without a device sequence number no stall is counted. `sensor_data` is unchanged.

For supported HSB CoE cameras, `capture_timestamp_ns` in the Image header and
both sample envelopes uses HSB first-data time, projected into the graph clock.
It marks data reaching the FPGA, not host reception or a calibrated optical
exposure event. This departs from the HSDK5 Image schema's integration-start
convention. Do not derive exposure midpoint from this header and exposure duration.
Non-HSB cameras retain SIPL capture-end time; mixed transports do not share an
optical timestamp convention.

HSB requires continuously maintained [NVIDIA host PTP setup](https://docs.nvidia.com/holoscan/sensor-bridge/getting-started/host-setup),
with the transmitting PHC synchronized to `CLOCK_REALTIME` using `phc2sys -O 0`.
The operator uses a frame's HSB timestamp only if it is within one second of host
time when the operator processes the frame. That check does not prove PTP lock or
convergence, and it cannot tell an unsynchronized HSB from a delay: a correctly
timestamped frame that waited more than a second, for example in a queue through
a stall, is rejected too. A frame without a usable HSB timestamp (missing,
invalid, or outside that second) is skipped, with a warning after startup, and
the next frame the operator publishes is marked degraded, as after a frame SIPL
dropped. The run fails only if frames keep being rejected for 30 seconds: that
window starts with the first rejected frame, a usable frame ends it, and it is
checked as frames arrive, so a capture that stops delivering frames fails on the
frame wait (`timeout_us`) instead. At startup, it is the time HSB has to reach
host time.
There is no fallback to Tegra timestamps. The operator does not monitor PTP
health. Keep PTP running and avoid host realtime clock steps during a session,
since the graph-clock offset is measured once.

The `sensor_data` metadata also forwards SIPL's `frameCaptureStartTSC` and
`frameCaptureTSC` as `frame_capture_start_tsc` and `frame_capture_end_tsc`.
Both are raw ARM Generic Timer ticks, not nanoseconds or buffer delivery times.
SIPL reports exposure duration separately in `exposure_time`; it is
not a frame-capture duration and cannot establish an exposure midpoint from
capture end alone. The raw start and end ticks remain available for diagnostics.

### Constructor

```cpp
explicit SIPLCaptureOp(
    std::shared_ptr<SIPLCaptureService> service,
    std::uint32_t camera_index,
    holoscan::MemoryKind memory_kind = holoscan::MemoryKind::kCudaDevice);
```

`service` is the shared `SIPLCaptureService` managing the camera rig. The
graph retains it as part of the operator factory, and each constructed
operator shares its lifetime. `camera_index` selects the operator's camera
within that rig and is validated during discovery.

`memory_kind` selects where the published frame is allocated: `kHost`, `kPinnedHost`, or
`kCudaDevice` (default). This is a constructor argument because `setup()`
freezes the placement into the frame port contract. Pick the
placement your own consumer needs: a GPU-resident consumer wants the
default `kCudaDevice`, and a host-only consumer (e.g. writing frames to
disk, as in [sipl_frame_saver](../../applications/sipl_frame_saver/README.md)) should
request `kHost` or `kPinnedHost` rather than paying its own device-to-host
copy downstream. `kCudaDevice` additionally requires the application to
bind a device via `CompileOptions::deployment.bind_tensor_output_device()`;
the binding must be *absent* for the two host kinds.

```cpp
auto camera = graph.op<SIPLCaptureOp>(
    "camera", service, /*camera_index=*/0U, holoscan::MemoryKind::kHost);
```

Multiple `SIPLCaptureOp` instances can share one `SIPLCaptureService` for a
multi-camera rig (see [sipl_stereo_monitor](../../applications/sipl_stereo_monitor/README.md));
the service starts streaming when the first operator arms and tears down
when the last one stops.

## SIPLCaptureService

Owns the NvSIPL pipeline: device discovery, buffer pool allocation, and the
capture thread. Constructed once per rig and shared by every `SIPLCaptureOp`
in it:

```cpp
auto service = std::make_shared<SIPLCaptureService>(
    camera_config,       // SIPL camera configuration name, e.g. "VB1940"
    json_config,          // vendor JSON platform config path (optional for single-sensor)
    raw_output,           // RAW sensors: true = Bayer, false = NV12/ISP
    capture_queue_depth,  // default 4
    nito_base_path,       // default "/var/nvidia/nvcam/settings/sipl"
    timeout_us,           // default 3,000,000: how long to wait for a camera's next frame
    cuda_device,           // default 0; GPU that consumes frames
    link_masks,            // optional plain GMSL link mask for each transport
    yuv422_overrides);     // optional packed-YUV sensor format corrections
```

Packed YUV422 sensors always publish their native capture buffers and bypass the Jetson ISP,
regardless of `raw_output`. This allows
one service to own a mixed rig in which RAW sensors publish ISP-produced NV12 while UYVY or YUYV
sensors publish direct capture output. `link_masks` selects the physical GMSL links before SIPL
configures the platform. `yuv422_overrides` restores sensor formats that the SIPL JSON query parser
does not retain. Overrides are validated against the full platform before masking; format conflicts
and driver settings are evaluated only for the selected modules. Sensors within a GMSL module must
use a consistent RAW/YUV format.

UYVY and YUYV frames use their corresponding standard Image encodings. Their single-plane
`plane_layouts` is empty; the uint8 Tensor has shape `(height, packed_row_bytes)` and explicit
byte strides `(row_pitch, 1)`. NV12 keeps its two plane records.

YUV422 format overrides leave EEPROM addresses unchanged; EEPROM configuration remains under
platform/driver control.

`link_restore_delay_ms` is an optional vendor-driver compatibility setting, disabled by default.
It and the generated `NVSIPL_SENSOR_INPUT_FORMAT_LINK*` environment variables target vendor
drivers; stock R39.2.1 SIPL drivers do not read these variables. Driver environment overrides are
restored when the session ends or initialization fails. Applications should enable these
settings only for a driver known to require them.

## Python

With Python enabled (`HOLOSCAN_CAMERA_BUILD_PYTHON=ON`), the Camera Python provider exposes
`holoscan_camera.SIPLCaptureService` and the registered operator
`holoscan_camera.operators.SIPLCaptureOp`, which takes its service as the
`service` constructor handle, with `camera_index` and `memory_kind` (`"device"`,
`"pinned"`, or `"host"`). See the [SIPL Python bindings](python/README.md)
for the build and the API,
[sipl_capture](../../applications/sipl_capture/README.md) for a capture sample,
and the Python version of
[sipl_player](../../applications/sipl_player/README.md#python-version) for a
viewer with HoloViz.

The operator library registers its row and defines the handle type, so it needs a
Holoscan SDK with constructor handles.

## Buffer ownership

In ISP mode, the service copies the optional HSB metadata from each completed RAW
buffer and releases RAW before waiting for ISP. The acquisition worker blocks only
on the ISP completion queue and drains RAW completions without blocking before and
after that wait, so RAW capture slots are freed as soon as they complete and a
backlog of finished ISP frames cannot build up behind a wait for the next RAW.
RAW and ISP dequeue order is not
a frame identity: metadata is matched by exact, nonzero capture-start TSC using
a history bounded by `capture_queue_depth`. Missing matches produce
`hsb_valid=false`, with a rate-limited debug count. No RAW image copy is added.
HSB fields come from the last bottom-embedded row exposed by SIPL on CoE cameras,
not image-buffer padding. `hsb_valid` means a record with a nonzero first-data time
and valid nanosecond fractions was read and associated; it does not mean PTP is synchronized
or that first-data time equals optical exposure time. HSB frame counters can have
different startup offsets across cameras; do not pair stereo images by them alone.

The operator still copies image pixels into a Holoscan-owned tensor so downstream
consumers do not retain SIPL capture slots. It waits for that copy to finish on
the operator's CUDA stream before releasing the source. ISP metadata is copied
by value before release.

## Tests

HSB hardware tests require the PTP setup above, running throughout the test.

```bash
./holoscan_camera test sipl_capture_op --language cpp --ctest-options "-L unit"   # no hardware needed
SIPL_CAMERA_CONFIG=<name> ./holoscan_camera test sipl_capture_op --language cpp \
  --docker-opts=--privileged --ctest-options "-L hardware"
```

Name the operator: `test holoscan-camera` builds no component unless
`HOLOSCAN_CAMERA_BUILD_ALL` is on. The hardware tests need a privileged container,
like the SIPL applications, whose metadata asks for one: NvSIPL reads
`/proc/device-tree/model`, which Docker hides from unprivileged containers, and
opening the cameras needs device access they don't have.

`sipl_operator_catalog_test` covers the registry row without a camera. The hardware tests skip when `SIPL_CAMERA_CONFIG` is unset. The wrapper forwards
`SIPL_CAMERA_CONFIG`, `SIPL_JSON_CONFIG`, `SIPL_CAMERA_INDEX`, `SIPL_CUDA_DEVICE`, and
`SIPL_RAW_OUTPUT` into the test container when they are set (see
[`pyproject.toml`](../../pyproject.toml)). `SIPL_JSON_CONFIG` must name a path
inside the container, such as a file under `/workspace/holoscan_camera`.
Set `SIPL_RAW_OUTPUT=0` to test ISP output for RAW sensors; the default is raw output.

See downstream applications for full working examples:
[sipl_player](../../applications/sipl_player/README.md) (every camera of a
configuration, shown with HoloViz),
[sipl_frame_saver](../../applications/sipl_frame_saver/README.md) (single camera,
save to disk) and [sipl_stereo_monitor](../../applications/sipl_stereo_monitor/README.md)
(two cameras, one shared service). The frame saver and the stereo monitor default
to `kHost` output. `sipl_player` and the stereo monitor's `--gpu` mode are
device-output capture examples: they select `kCudaDevice` and bind the frame
outputs to the CUDA device. `SIPLCaptureOpCompileTest` provides additional compile
coverage in
[tests/sipl_capture_op_test.cpp](tests/sipl_capture_op_test.cpp).

## Benchmarks

See the [SIPL benchmarks and qualification results](benchmarks.md) for recorded
stereo-sync stability and camera-firmware observations.

## FAQ

**Wrong `image_bfbs_generated.h` picked up at build time?** Mixing headers
from two different Holoscan SDK installs on the same include path (e.g. a
stale `install/` dir reused across an SDK pull) is unsupported and produces
undefined behavior. Wipe and reinstall the SDK (`./run clear_cache` in
`holoscan-sdk`) rather than trying to fix include ordering downstream.

### Mixed-rig validation

The service tests use a recording SIPL backend to check sparse sensor IDs, reordered modules,
multiple sensors per module, RAW/ISP versus packed-YUV pipeline selection, and cleanup after
pipeline or streaming startup failure. These tests do not require cameras. The
`SIPLOrchestration.RealApplyMaskPreservesSelectedSensorIdsAndPipelineModes` test also invokes the
real SIPL Query library; it requires the matching Jetson BSP and a visible device tree. It skips
when `/proc/device-tree/model` is unavailable (for example, in an unprivileged container).

Before qualifying a physical rig, test simultaneous RAW-to-NV12 and native packed-YUV capture
with both host and device output, each supported link-mask combination, and repeated stop/start
of the same service. Verify sensor identity, frame counts, encoding, row strides, and image content.
A UYVY capture does not qualify YUYV: the camera and driver must actually produce YUYV bytes.
For sensors with embedded lines, compare the published dimensions and first/last image rows with
the sensor's active region and the driver's NvSci layout; zero-embedded-line tests do not qualify
that mode. Software failure injection does not replace recovery testing on the physical rig.

For an in-session operator restart, request `LifecycleStage::kArm` or an earlier stage.
The current SDK invalidates notification senders during restart and only allows acquiring
a replacement in `kArm`; a `kStart`-only restart can resume capture without waking `compute()`.
The hardware restart tests retain one `RunSession`, restart the same operator twice, and
require both output ports to resume. Repeated `run_async(plan)` calls create new operator
instances and do not cover this path.
