# `manus_glove` Python Binding

The binding exposes the MANUS SDK through a small pull-based Python API. C++
receives SDK callbacks continuously and caches the latest frame; Python getters
return that latest frame at the caller's pace.

## API

The module exposes `manus_glove.ManusGlove` and `NodeInfo` objects.

| Call | Return | Description |
|---|---|---|
| `connect(mode, world_coordinates, timeout_seconds)` | `bool` | Initialize and connect to the glove/Core. |
| `disconnect()` | `None` | Stop the SDK and clear cached state. |
| `is_connected()` | `bool` | Current wrapper connection state. |
| `get_glove_id(side)` | `int` | Glove id for `left` or `right`, or `0`. |
| `vibrate_fingers(side, powers)` | `int` | Send one five-finger haptic command; powers are Thumb/Index/Middle/Ring/Pinky in `[0, 1]`. Returns `1` on success, `-1` when disconnected, `-2` on SDK transport failure, or `-3` for invalid powers. |
| `get_raw_skeleton(side)` | `numpy.ndarray` | Latest `(N, 10)` pose array. |
| `get_raw_skeleton_snapshot(side)` | `dict` | One atomic skeleton, callback sequence, arrival and source-time snapshot. |
| `get_recording_diagnostics()` | `dict` | Native trace lifetime `events_dropped` count. |
| `drain_recording_events()` | `list[dict]` | Drain the bounded raw-skeleton callback trace. |
| `set_recording_enabled(enabled)` | `None` | Arm/disarm native traces while keeping the source cache live. |
| `get_raw_skeleton_both()` | `dict` | Latest arrays for both sides. |
| `get_ergonomics()` | `numpy.ndarray` | Merged `(40,)` ergonomics array. |
| `get_node_info(side)` | `list[NodeInfo]` | Static node hierarchy in skeleton-row order. |
| `set_calibration(side, mcal_bytes)` | `int` | Write calibration data to a glove. |
| `drain_debug_events()` | `list[dict]` | Read and clear diagnostic events. |

Raw skeleton columns are ordered as:

```text
position x,y,z | quaternion w,x,y,z | scale x,y,z
```

See the examples for connection, calibration, recording, and visualization
patterns.

## Source provenance and compatibility

`get_raw_skeleton_snapshot` copies data and metadata under the same mutex.
`sequence` advances per side on each SDK callback publication, including a new
callback with an unchanged pose; Python reads do not advance it. Unknown glove
IDs are ignored until landscape discovery resolves their side. `host_arrival_ns`
uses Linux `CLOCK_MONOTONIC`, the same clock used by Python `time.monotonic_ns()`;
it measures callback entry, not hardware capture. `source_timestamp_raw` retains
`RawSkeletonInfo.publishTime.time`, the SDK's compressed Manus timestamp, with
domain `manus_sdk_compressed_timestamp`. It is not decoded into nanoseconds:
`source_timestamp_ns` is null. This SDK structure has no tracking quality flag,
so `tracking_valid` is null; `valid` means a nonempty callback skeleton only.

The 256-entry native trace uses a nonwaiting producer lock. Full-buffer or lock
contention drops increment `events_dropped`; drains never clear the lifetime
counter. No callback does file I/O. The Python recorder must baseline pre-session
loss, then reject new in-session loss. Legacy array getters are unchanged, but
freshness-aware Manus teleoperation requires rebuilding this binding. The Python
source holds repeated short-interval samples without retarget/filter updates and
stops when `source_timeout_s` expires (default 0.2 seconds). Missing gloves at
bimanual startup remain optional; loss of a previously active glove is bounded.

The Python teleoperator's `begin_recording_diagnostics()` disarms, drains
pre-session traces without clearing loss counters, emits the discarded count,
then rearms. `end_recording_diagnostics()` disarms native traces before the
recorder's final drain. Brief tracking recovery reseeds the output filter from
the last held target, with the recovered raw pose as its derivative reference;
the tracking gap is not interpreted as high joint velocity.
