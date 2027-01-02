# Native simulator rendering performance

## Chase Lab and optional fidelity

Compare the simulator with `6b6d1030` using Release builds, GCC 14.2
on x86-64 Linux, four hardware threads and the same JPEG library. The
unattended executable links no SDL, desktop, recording or survey code.
The extra rendering and measurements are opt-in.

### Headless defaults

Six pairs of `automa-native-sim --benchmark`, alternating which version
ran first, gave the following medians. The default worker count was four.
The benchmark warms up for 1,000 steps with forward throttle and 0.35
steering. Most of the timed steps are in sustained contact.

| Workload | Before | With lab changes |
| --- | ---: | ---: |
| 100,000 physics steps | 22.79 ms | 18.95 ms |
| 30 camera frames at 640×480 including JPEG | 1,593.22 ms | 1,621.12 ms |
| Total JPEG bytes | 831,960 | 831,960 |

The median camera total was 1.8% higher. The six runs took
1,585–1,601 ms before and 1,615–1,627 ms after. Scheduling and CPU load
affect wall times. Treat these as local observations.

### Moving vehicle

To measure motion separately, start the default map at spawn. Alternate
50 full forward and 50 full reverse steps at zero steering. Time
`World::step()` and the input assignments for 500,000 steps after 1,000
warmup steps. These shuttles have no contacts. The table gives median
process CPU time per tick over nine runs in alternating order. The last
row uses `lab::Drive::advance(1./60, keys)` with the same inputs for
100,000 timed ticks, including recording, history and a scan every sixth
tick, without rendering.

| Configuration | ns / step |
| --- | ---: |
| Before | 153 |
| Default | 120 |
| Empty fidelity object | 120 |
| 200 ms startup lag | 94 |
| Raised floor | 169 |
| Wood, pad and 200 ms lag | 139 |
| RC with reverse ratio 1 | 523 |
| RC with reverse ratio 1 and raised floor | 739 |
| Desktop drive logic at defaults | 7,773 |

Distant boxes can now be rejected before transforming the sweep into
object space. A delayed reversal skips the sweep during its first 12
ticks. It also travels less far. For the [RC model](rc.md) use
`"driveModel":"rc","rc":{"reverseRatio":1}` under `fidelity` to keep the
shuttle away from the walls. The inputs match but the trajectories differ.
With optional fidelity off, 800,000 steps on the four existing scenes matched the
original pose, intended and signed
distances, yaw, travel fraction and contact flag byte for byte. This
included long steps, mixed throttle and steering and 116,217
contact-limited transitions. The 38 files in the example dataset matched
byte for byte as well.

### Camera cost

Build `native-sim-bench` for both revisions. Run the following from the
repository root with each build, first before, then twice with the changes,
then once more before. Each tour samples 35 evenly spaced poses from all
140 and measures RGB rendering, lens resampling and JPEG. Both RGB and
JPEG hashes matched between revisions on all five tours.

```sh
export AUTOMA_NATIVE_RENDER_WORKERS=4
simulator/native/build/native-sim-bench --full-only --hash --frames 35 --warmup 8 --width 640 --height 480
```

Each cell gives median / p90 milliseconds per frame.

| Tour | Before 1 | After 1 | After 2 | Before 2 |
| --- | ---: | ---: | ---: | ---: |
| chaser-depth-obstacles | 51.03 / 53.20 | 51.69 / 61.16 | 52.00 / 53.74 | 51.64 / 53.07 |
| showcase-boxes | 55.35 / 60.61 | 58.19 / 67.27 | 56.37 / 60.19 | 54.99 / 57.95 |
| showcase | 71.02 / 83.94 | 74.91 / 87.48 | 74.47 / 87.25 | 74.11 / 88.85 |
| stress | 81.66 / 94.84 | 53.82 / 60.05 | 55.80 / 69.25 | 97.01 / 114.26 |
| room-run6 | 88.80 / 109.10 | 72.55 / 89.76 | 68.43 / 75.95 | 99.25 / 111.70 |

As a separate check, `--frames 140 --warmup 12` visited every tour pose.
All five RGB and JPEG hashes again matched the original build. The four
original regression hashes are also listed under [lens overscan](#lens-overscan).

| Tour | Before, median / p90 ms | After, median / p90 ms |
| --- | ---: | ---: |
| chaser-depth-obstacles | 51.08 / 52.22 | 62.37 / 63.64 |
| showcase-boxes | 55.92 / 59.32 | 56.81 / 66.12 |
| showcase | 73.44 / 86.13 | 84.92 / 104.59 |
| stress | 82.41 / 93.12 | 66.84 / 76.37 |
| room-run6 | 99.47 / 115.28 | 83.55 / 94.12 |

The default tour had substantial wall-time variation. Four more pairs
with just this tour, alternating which version ran first, gave medians
of 53.63–64.70 ms before and 52.01–92.54 ms after. Across those runs,
median process CPU time for the whole command including startup and warmup
was 25.56 s before and 25.35 s after. With one worker, two 35-pose runs
per build gave medians of 90.78 and 91.07 ms before, 91.87 and 91.54 ms after.
Treat speed differences on short tours with caution. Complex scenes with
at least 64 parts can now use an angular index to reduce candidate tests.

For the following runs with 35 frames and eight warmups, append
`--map FILE` using a copy of
`chaser-depth-obstacles.json` with the indicated [fidelity](fidelity.md)
settings. Run in table order and then reverse order. Lag and the pad can
change the sampled poses. Only the texture-only comparison holds poses
fixed. The default and empty-object hashes also matched.

| Selection | Run 1 | Run 2 |
| --- | ---: | ---: |
| Empty fidelity object | 52.00 / 59.54 | 61.63 / 64.69 |
| Wood | 55.87 / 57.76 | 67.52 / 74.36 |
| 200 ms startup lag | 51.40 / 52.13 | 51.20 / 52.28 |
| Raised floor | 72.88 / 75.16 | 71.46 / 73.16 |
| Wood, pad and 200 ms lag | 74.16 / 77.84 | 74.14 / 75.73 |

### Studio and capture profiles

Use the same 35-pose command with `--map studio`, changing width and
height as shown. Run the configurations in table order and again in reverse.
For **Fast** use a copy of the Studio map with `light.points` removed and
all `light.directionals[].shadowStrength` values set to zero, retaining
contact shading. Each configuration reproduced its own RGB and JPEG hashes.

| Studio configuration | Median / p90 ms, run 1 | Median / p90 ms, run 2 |
| --- | ---: | ---: |
| Fast, 320×240 | 12.94 / 16.70 | 12.11 / 13.72 |
| Scene, 160×120 | 6.43 / 8.78 | 6.54 / 9.19 |
| Scene, 320×240 | 21.05 / 29.32 | 20.51 / 29.63 |
| Scene, 640×360 | 58.60 / 81.16 | 58.41 / 82.25 |
| Scene, 640×480 | 81.63 / 111.31 | 78.66 / 109.85 |

A separate 320×240 pass without `--full-only` measured the median
shadow delta at 7.02 ms. This includes point and directional shadows
and contact shading. The texture delta was 2.52 ms. The full frame took
20.42 ms including 2.61 ms of lens sampling and 0.43 ms of JPEG encoding.
These host costs are independent of the [modeled device budget](camera.md).
Use smaller frames to increase throughput when rendering limits the stream.

### Repeated work

These comparisons isolate changes within the new lab and streaming
paths. They use the same inputs on either side of each change.

- Alternating QQVGA and VGA images through one camera sampler for 120
  frames including a byte sum took 8.65 ms per frame with one cached
  grid and 6.14 ms with the last two sizes cached. The output checksum matched. At fixed VGA
  the times stayed within 11.6–11.8 ms. Only a second size allocates
  a second grid.
- With one paused QQVGA Pi 4 subscription, hold for 1.6 seconds, issue
  50 profile queries during that pause, step, reset and shut down. Avoiding a world copy
  on every stream poll reduced median server CPU time over three runs
  from 0.269 to 0.200 s for Studio and 1.000 to 0.170 s with 1,000
  obstacles. The figures include startup.
- Five alternating runs of a sparse 20,000-step fork took a median
  788 ms before and 524 ms after comparing unsampled rows directly
  with canonical bytes. Reusing an unchanged camera view for 80
  stationary ghost captures reduced median time from 921 to 375 ms.
  For a moving camera the corresponding times were 928 and 926 ms.
  Ghost artifacts matched byte for byte. Callback timings vary in
  fork reports. These measurements isolate the individual optimizations.

### Local stream measurements

With separate host and viewer processes, 100 loopback observer polls
on Studio took 0.173 ms median and 0.299 ms p95 round trip excluding
rendering. Re-serializing the scene payload as JSON used about 5.2 kB.
The subsequent compact JSON pose payloads were about 432 bytes. These
figures do not predict WAN latency.

A separate front stream trial used 16 image-based steering decisions
on Switchyard at quality 0.8 with three renderer workers. Request 30 Hz
and step a paused server by four 60 Hz ticks between decisions. The first two timing columns
measure source to publication on the same monotonic clock. A separate
eight-frame live segment measured the peak rate from the shortest
interval between source timestamps.

| Mode and model | Median ms | p95 ms | Scheduled Hz | Peak Hz |
| --- | ---: | ---: | ---: | ---: |
| 160×120 native | 2.78 | 3.38 | 30 | 29.68 |
| 320×240 Pi 4 busy | 47.20 | 47.82 | 15 | 14.93 |
| 640×360 Pi 4 | 59.20 | 59.57 | 15 | 14.98 |
| 640×480 Pi 4 busy | 169.17 | 169.62 | 5 | 4.99 |

The service time can exceed the modeled delay. The stream also pays for
host rendering and scheduling. These short local runs exercise the
[protocol](remote.md) and timing model. They do not benchmark a Pi.

### PiCar rendering

These timings cover rendering, camera processing and JPEG encoding at the
same tour poses, alternating builds with one renderer worker on x86-64
Linux. Standard and PiCar are from the detailed-surface build. The middle
column is the preceding PiCar build, available as `picar-v1` for replay.
Cells give median / p95 / worst milliseconds over 80 frames, or 40 at
640×480. Use `native-sim-bench --camera-rendering picar` for the stages.

| Map and size | Standard | Earlier PiCar | PiCar |
| --- | ---: | ---: | ---: |
| switchyard 160×120 | 3.8 / 4.0 / 4.4 | 9.8 / 10.3 / 10.7 | 20.8 / 25.4 / 26.0 |
| switchyard 320×240 | 14.9 / 15.3 / 22.1 | 34.9 / 35.7 / 35.9 | 70.5 / 78.3 / 83.8 |
| switchyard 640×480 | 58.9 / 61.2 / 71.3 | 130.0 / 131.7 / 133.3 | 252.6 / 280.2 / 284.3 |
| room-run6 320×240 | 34.9 / 39.5 / 44.2 | 56.7 / 70.9 / 72.7 | 74.3 / 104.5 / 108.1 |
| room-run6 640×480 | 134.5 / 152.6 / 153.6 | 228.5 / 264.9 / 268.5 | 269.4 / 340.1 / 346.7 |
| studio 320×240 | 40.4 / 59.8 / 61.2 | 84.6 / 126.6 / 130.1 | 128.6 / 158.9 / 160.6 |
| studio 640×480 | 158.3 / 231.2 / 232.3 | 282.5 / 407.1 / 412.8 | 417.3 / 512.2 / 526.5 |
| showcase 320×240 | 37.8 / 41.8 / 43.8 | 71.9 / 85.9 / 87.7 | 67.1 / 75.5 / 77.2 |
| showcase 640×480 | 149.8 / 160.8 / 160.8 | 320.6 / 353.5 / 355.6 | 244.2 / 263.3 / 265.2 |

PiCar took 1.6 to 5.5 times as long as Standard. The ratio is highest in Switchyard,
where Standard has little to shade. Surface patterns, surrounding light and
refined edges account for most of the difference. Camera processing runs on the
calling thread. In a separate six-pose check across Switchyard and Studio,
this stage alone took 31–32 ms at 640×480 and 7–8 ms at 320×240 (medians).
Ray tracing uses the worker pool. A quarter of the pixels at most receive
extra rays. This caps sampling work, though the cost per ray still depends
on the scene. The benchmark's CSV reports median and p90, while this table
summarizes individual frames.

At 640×480, relative to the preceding PiCar build, median time increased
by 18% on Room 06, 48% on Studio and 94% on Switchyard. It fell by 24% on
Showcase. If throughput matters, compare modes on the same trajectory
and machine. Lower resolution and the original surfaces remain explicit
choices. The renderer never switches to them to meet a deadline.

### Desktop refresh

In a 1280×800 Linux window on a virtual display with software graphics
and three renderer workers, drive a continuous full-left circle from
Switchyard spawn in follow view. After about half a second, sample a
moving strip of the presented camera image for six seconds. Counting
distinct changes gave approximately 60, 45 and 19 updates/s at 240×180,
320×240 and 640×480 respectively. At 320×240 with wood, pad and 200 ms
lag the result was about 44 updates/s. The runs each accumulated
410–411 physics steps in about 6.8 seconds including control setup.
These approximate display rates apply to one course. Measure camera-stream
delivery and driver decision latency separately. The render thread
keeps only the newest pending pose. Reduce **View size** for a faster
preview at the same simulation speed.

## Lens overscan

The lens now samples scene content across the full distorted frame. Each
axis keeps its original pitch in the middle two thirds and spreads its outer
samples up to the corner ray required by `1 + barrelDistortion * radiusSquared`.
This keeps the centre projection and bilinear filter and still traces one
primary ray per output pixel. A uniform, native-pitch overscan at the bundled
distortion of 0.12 would trace about 54% more rays per frame. Across all 140
legacy and showcase poses, every pre-JPEG RGB byte matched the previous
renderer in the central 384×288 pixels of each 640×480 frame.

The current 140-frame checksums below use `native-sim-bench --full-only --hash`.
The last two columns give whole-frame median / p90 milliseconds on the same
toolchain and poses, before (`d86c1f91`) and after the lens fix.

| Map | RGB FNV-1a | JPEG FNV-1a | Before (ms) | After (ms) |
| --- | --- | --- | ---: | ---: |
| chaser-depth-obstacles | `94563b7e631b441c` | `ab83fb261b0bb4c5` | 16.85 / 18.07 | 16.25 / 17.13 |
| showcase-boxes | `64e0861e166eadaf` | `e6e27482efa1b349` | 17.89 / 19.37 | 17.92 / 19.71 |
| showcase | `ed3620d7cb95affb` | `200c346636e39e8b` | 24.23 / 28.37 | 24.56 / 29.19 |
| stress | `600406374178b2ec` | `8fca7f5f7348050e` | 28.88 / 33.10 | 29.22 / 33.72 |

| Tour | SHA-256 of 140 JPEGs concatenated in frame order |
| --- | --- |
| showcase-boxes | `fd45a0869755bb4451f4792f36f06b0ad69a5d20d68c713d5298c8f3d9afc2e9` |
| showcase | `6ca0b1ba0b77a7251272f596f08f8f4473385daec8115ea67b019194300df431` |

## Historical consolidated measurements

The paired measurements use an arm64 Release build with Apple Clang
21.0.0 and libjpeg-turbo 3.1.1 on an eight-core Apple M1. Each invocation
warms up with 12 frames and measures all 140 poses per map at 640×480.
The reference uses four scanline workers and the optimized build uses the
default eight workers. Both use the same poses, assets, camera calibration,
and JPEG settings. The timings exclude physics and WebSocket delivery.

Whole-frame time includes rendering, lens sampling, and JPEG encoding.
Each cell gives median / p90 milliseconds.

| Map | Before 1 | After 1 | Before 2 | After 2 |
| --- | ---: | ---: | ---: | ---: |
| chaser-depth-obstacles | 67.03 / 68.75 | 16.74 / 17.38 | 67.18 / 69.64 | 17.30 / 18.66 |
| showcase-boxes | 88.49 / 96.53 | 17.83 / 19.43 | 94.72 / 104.02 | 17.94 / 19.58 |
| showcase | 128.16 / 161.39 | 24.26 / 28.50 | 129.29 / 161.52 | 24.38 / 28.65 |
| stress | 158.01 / 196.76 | 28.89 / 32.79 | 159.09 / 194.63 | 28.81 / 33.20 |

The renderer stage alone took the following median / p90 milliseconds.

| Map | Before 1 | After 1 | Before 2 | After 2 |
| --- | ---: | ---: | ---: | ---: |
| chaser-depth-obstacles | 59.32 / 60.87 | 12.49 / 12.85 | 59.48 / 61.23 | 12.81 / 13.84 |
| showcase-boxes | 79.85 / 87.49 | 13.30 / 14.79 | 85.81 / 94.22 | 13.43 / 14.95 |
| showcase | 120.43 / 153.67 | 19.31 / 23.39 | 122.16 / 153.72 | 19.43 / 23.67 |
| stress | 149.51 / 188.95 | 23.85 / 27.80 | 151.36 / 186.71 | 23.84 / 28.16 |

The four invocations ran sequentially with builds, tours, and tests stopped.
Two `top` samples immediately before the first run showed 94.4% and 94.6%
idle CPU. The 1-, 5-, and 15-minute load averages include the benchmark's own
work once it starts.

| Invocation | Load at start | Load at end |
| --- | --- | --- |
| Before 1 | 4.20, 7.14, 7.48 | 5.47, 7.01, 7.41 |
| After 1 | 5.47, 7.01, 7.41 | 6.14, 7.09, 7.43 |
| Before 2 | 6.14, 7.09, 7.43 | 5.34, 6.69, 7.26 |
| After 2 | 5.34, 6.69, 7.26 | 6.38, 6.86, 7.30 |

The four existing RGB regression fixtures and their renderer IDs match.
On both benchmark repeats, all four maps reproduced the reference's RGB
and JPEG FNV-1a checksums listed in the historical prototype results below.
For both complete JPEG tours, `cmp` matched each frame against PR #592.

| Tour | Matching JPEGs | SHA-256 of JPEGs concatenated in frame order |
| --- | ---: | --- |
| showcase-boxes | 140 | `9a5e12dbd5e2215cfa763a78ae63138adc626f7ea1e8efd996f8fc097c8a9cb8` |
| showcase | 140 | `2850631072f769ba314cd273c4e70711888a6df8b529a52c8fc904b0356c30ff` |

These four-map measurements predate the run 6 merge. The default benchmark
now also runs `maps/room-run6.json`. Use `--map` to select one map.

## Reproduce the consolidated comparison

The consolidated reference is `9b08eda7` (PR #592). Benchmark commit
`3ba83ee6` adds the harness to that renderer. The original research report
came from `0a5c3134` and its measurements are preserved below.

Build `native-sim-bench` and `native-sim-tour` in Release for the benchmark
commit and the consolidated revision (`d86c1f91`), using the same compiler and JPEG library.
For offline CMake configuration, use the `FETCHCONTENT_SOURCE_DIR_*` paths
in the [native README](../README.md). Point `JPEG_INCLUDE_DIR` and
`JPEG_LIBRARY_RELEASE` to the same libjpeg installation if CMake finds
headers and the library in different installations.

```sh
build=simulator/native/build
unset AUTOMA_NATIVE_RENDER_WORKERS
for run in 1 2; do
  for bench in "$build/baseline/native-sim-bench" "$build/native-sim-bench"; do
    uptime
    "$bench" --frames 140 --warmup 12 --full-only --hash || exit
    uptime
  done
done
simulator/native/build/native-sim-bench --map /absolute/path/to/map.json --full-only
```

Clear `AUTOMA_NATIVE_RENDER_WORKERS` to measure the default worker count.
The baseline uses four scanline workers. The current renderer shares one
persistent tile pool across captures and streams. It caches projected shadow
candidates by immutable map identity and lens sampling by configuration and
image size. Shadow samples still use the original bias, ray limit and exact
intersection tests. Grazing lights, extreme bounds and oversized candidate
lists use the original shadow BVH. The [native README](../README.md#verification-and-measurement)
describes when cache entries are replaced.

For JPEG byte comparisons, run both builds from the repository root using the
same map file and empty output directories. The default tour writes 140 frames
in each directory.

```sh
native=simulator/native
build=$native/build
for map in showcase-boxes showcase; do
  before=$build/identity/before-$map
  after=$build/identity/after-$map
  "$build/baseline/native-sim-tour" "$native/maps/$map.json" "$before" || exit
  "$build/native-sim-tour" "$native/maps/$map.json" "$after" || exit
  for frame in "$before"/frame_*.jpg; do
    cmp "$frame" "$after/${frame##*/}" || exit
  done
done
```

## Historical measurement method

The reference is native simulator revision `6c321229` with the benchmark
target added. Measurements used an arm64 Release build (`-O3 -DNDEBUG`),
Apple Clang 21.0.0 and libjpeg-turbo 3.1.1 on a fanless Apple M1 MacBook Air
with four performance cores, four efficiency cores, 16 GB RAM and macOS
27.0.1. CMake used existing local IXWebSocket and nlohmann/json source
directories. No dependencies were downloaded.

```sh
cmake -S simulator/native -B simulator/native/build -DCMAKE_BUILD_TYPE=Release
cmake --build simulator/native/build --target native-sim-bench
simulator/native/build/native-sim-bench --frames 140 --warmup 12 --hash
```

For offline configuration, use the two `FETCHCONTENT_SOURCE_DIR_*` overrides
in the [native README](../README.md). On this machine the JPEG include path
was explicitly set to the same Homebrew installation as the linked library
because CMake also found Mono's JPEG headers.

The harness uses forward throttle 1, steering 0.57 and captures after physics
steps 1, 4, 7, …, 418, like `native-sim-tour`. Short runs select poses evenly
throughout that circuit. Each pass warms up and then starts measuring at the
first pose again. Loading, physics, hashing, file I/O, JSON/base64 and WebSocket
delivery are outside the timed region. Camera output is 640×480, JPEG quality
80 with the library defaults. `--map` selects one scene and `--full-only`
runs only the original rendering path. The output is CSV with wall-clock
medians and nearest-rank p90s.

The stress map keeps the showcase room and full-size props and adds four
groups of the same props scaled to 22% in its corners. It preserves asset
sharing, both lights, the materials and the full tour pose at every step.
It has 5× as many props, 4.7× as many visual parts and 5× as many
instanced triangles. The object count includes four fixed boundary walls
in both maps, so the total is 104 versus 24. It tests more traversal and more overlapping bounds
in the same room. A cluttered room with full-size props around the camera,
larger meshes, and more pixels covered by expensive materials can cost more.

The first pass directly measures the whole frame and its render, sensor and
JPEG stages. Two further passes turn shadow strength to zero and then also
remove textures, including embedded ones. The residual is primary rays,
flat shading and frame setup. The shadow and texture columns are differences
at matching poses. They include changes in scanline load balance and are
sensitive to frequency and scheduling changes between passes. Small negative
texture deltas show the resolution of this method. Independent percentiles
do not add up to the frame percentile.

## Historical baseline

Each cell gives median / p90 milliseconds over 140 timed frames.

| Map | Objects / parts / triangles | Total | Render | Rays and flat shading | Shadows, delta | Textures, delta | Sensor | JPEG |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| chaser-depth-obstacles | 7 / 7 / 0 | 70.3 / 75.3 | 62.4 / 66.5 | 17.9 / 19.0 | 44.2 / 48.2 | 0.2 / 1.4 | 7.3 / 7.7 | 1.03 / 1.20 |
| showcase-boxes | 14 / 14 / 0 | 91.8 / 96.6 | 83.1 / 87.9 | 23.1 / 25.7 | 59.6 / 65.3 | 0.1 / 2.0 | 7.7 / 7.8 | 1.18 / 1.23 |
| showcase | 24 / 54 / 12 | 135.5 / 168.7 | 127.6 / 160.8 | 28.1 / 37.7 | 99.0 / 127.0 | 0.1 / 2.9 | 6.7 / 7.6 | 1.10 / 1.20 |
| stress | 104 / 254 / 60 | 172.3 / 210.1 | 164.0 / 202.2 | 46.4 / 55.1 | 121.2 / 152.6 | −1.0 / 3.7 | 6.7 / 7.8 | 1.11 / 1.28 |

The baseline delivered compute capacity of 7.4 fps on the showcase and 5.8
fps on stress by median, and 5.9 and 4.8 fps at p90. The investigation measured
the full tour, which includes different views and lighting work at each pose.
The earlier 103/217 ms observations are useful as individual observations
without a matched build and sampling method. A separate full showcase pass
in this session measured 141/184 ms.

## Profile

`sample` could not attach to the local process. `xctrace` required a full
Xcode installation. The stage timings above and thread-local operation
counters from a separate 32-pose instrumented renderer provided the profile.
The following are mean counts per frame. BVH nodes include mesh BVH visits.
Primitive calls count the dispatch to a visual part, including parts that
miss and calls into the mesh kernel.

| Work | Showcase | Stress |
| --- | ---: | ---: |
| Camera rays | 307,200 | 307,200 |
| Shadow rays tested | 1.74 million | 1.74 million |
| Shadow BVH node tests | 23.20 million | 32.84 million |
| Shadow primitive calls | 6.20 million | 5.64 million |
| Primary BVH node tests | 4.27 million | 6.73 million |
| Primary primitive calls | 1.52 million | 1.73 million |
| Primary / shadow triangle tests | 32k / 81k | 32k / 81k |
| Texture calls / carpet calls | 288k / 144k | 288k / 144k |

1. **Shadow any-hit traversal and primitive tests** take about 99 ms on the
   showcase and 121 ms on stress. There are four rays per enabled soft
   directional light at surfaces facing it. In the showcase that is up to
   eight per hit, averaging six per shaded hit. Each traverses the top-level
   BVH from scratch even when directions and scene geometry are static.
2. **Primary rays and flat shading** take 28 ms and 46 ms. Binary slab tests,
   leaf candidate dispatch and world-to-local transforms dominate the work
   count. The BVH tests a leaf's group of up to four primitives after a
   single group bound check.
3. **Sensor distortion and vignette** take about 7 ms in a serial pass.
   It truncates the double-color buffer to 8-bit, computes radial addresses
   and gain, bilinearly samples and rounds. After the traversal changes it
   becomes a much larger fraction of frame time.

Textures are a small part of this workload. Half the shaded hits already
use the carpet, and removing all textures saves too little to distinguish
reliably from run-to-run drift. JPEG averages about a millisecond in the
median frame and is a lower priority.

## Options

Short experiments below sampled 32 evenly spaced poses per map with six
warmups. Each row is a trial against a 146/178 ms showcase and 177/211 ms
stress short-run reference unless it names a different parent. Numbers are
whole-frame median / p90 in ms except where marked. Sensor and JPEG timings
sometimes moved even when their implementations were identical. Small
differences and the ranking among close alternatives are inconclusive.
The combined prototype was tested over the full 140-frame tour.

| Option | Result and speed-up | Byte identity | Effort |
| --- | --- | --- | --- |
| Eight persistent workers and 64×16 tiles, with per-worker queues and stealing | 134/174 showcase, 147/178 stress alone. About 1.1×/1.2× versus the fixed four-band `std::async` renderer in that trial. A four-worker pool trial gave 215/317 and 277/420 during a slower run. See the combined test for the attainable throughput. | Independent pixel writes. No material or ray calculations change. | Low–medium. Bound concurrency across captures and test mixed core counts. |
| Keep flat part BVH, one world-space bound per part, and shared mesh BVHs | Current structure. Fine-grained leaf bounds plus the shadow index improved the tiled trial from 32.6/41.4 to 25.4/32.1 ms on showcase and from 39.1/45.6 to 32.9/39.4 ms on stress. Extra checks did not pay on their own on the baseline. | Verified for the combined prototype. Preserve nearest-hit range and original part order on equal hits. | Low–medium. Cache prepared parts and primary BVH by immutable map revision if rebuild time grows. |
| Top BVH over instances and second BVH per set of parts | A world-space two-level proxy gave 141/161 and 188/207. No consistent gain. It adds a bounds traversal that may only help when large repeated assets amortize it. A local-space per-asset tree can share memory and build work, but adds an instance transform and may visit looser world bounds. | Moved bounds and different traversal order need tests at grazing and coincident hits. Preserve mesh triangle tie behavior as well as the part tie-breaker. | Medium for a reusable local-space tree. |
| More expensive surface-area splits | An exhaustive axis/split proxy, built every frame, gave 175/206 and 216/396. No win here. A cached build with binned splits might help denser or larger meshes. | Mesh traversal order can change equal-distance UV/normal selection. | Medium. Measure node counts with preparation moved out of frames. |
| Analytic shapes versus tessellation | Analytic boxes/strips use one slab test. Cylinders and ellipsoids solve quadratics and compute UVs only for accepted primary hits. Meshes already reuse a triangle BVH. Tessellating each box or strip into 12 triangles raised the boxes-only median from 94 to 120 ms and showcase from 141 to 150 ms. Geometry winding was preserved and mesh UV fallback was used. | Triangulation changes starting-inside and edge rules, normals on curved parts, and UVs unless explicitly rebuilt. | Low to keep analytic shapes, medium to build compatible GPU meshes. |
| Directional projected candidate grids | Grid alone 71/99 and 61/92. Grid + eight tiles 33/41 and 39/46. The final version also caches the projected grids and checks individual part bounds. It projects conservatively along each of the original shadow directions and still calls the original any-hit kernels. | All original offsets, distances and four samples are kept. Grid cells contain candidate indices, with no cached lit/occluded bit. Use the BVH fallback for extreme coordinates and slopes. | Medium. Cache by ordered bounds and sample direction. Add boundary tests before production. |
| One hard shadow ray per light | 60/71 and 72/82, about 2.4× faster than the short reference. Median pre-JPEG PSNR 41.2 dB on showcase, 4.3% of pixels changed. | Removes penumbra levels and changes which thin features cast shadows. Requires a separate image baseline. | Low. |
| Shadow maps or cached visibility | Static orthographic depth maps make a sample a lookup. Single-depth or filtered maps have an estimated 5–15 ms potential in the tuned CPU path, depending on filtering and build amortization. Try only for a new visual backend. | Quantization of light-space coordinates, bias and thin/coplanar casters change visibility. A continuous hard visibility cache would need conservative cells and exact fallback near edges. | Medium–high. |
| Float, branchless slabs and NEON | Float BVH bounds 140/176 and 276/549 in noisy trials. Scalar finite-ray slabs without per-axis exits 169/198 and 262/362. Two-lane NEON FP64 XY slab tests with scalar Z 140/216 and 153/185. None demonstrated a repeatable standalone improvement. Float tested the BVH slab math only. | Sampled hashes matched for these variants. Float loses small padding at room scale and can cull a real hit. Retain double intersections, existing FMA policy, and partial-NaN/infinite or parallel-ray behavior. | Low for scalar prototypes, medium–high for a portable SIMD path. |
| Data layout and wider BVHs | Estimate 5–15% of tuned render time if profiling identifies leaf/gather stalls. Store hot shape data or four child bounds together and try coherent ray packets with an exact scalar fallback. | Layout alone is compatible. Changing order of arithmetic or tie resolution needs RGB validation. | Medium. |
| Bake the carpet at load | A 256 texels/world-unit nearest lookup of carpet variation used 22.5 MiB and did not show a frame-time gain (152/230 versus the paired 139/178). It changed 28.7% of pixels, median pre-JPEG PSNR 35.0 dB. | Finite resolution samples the procedural grain at different positions. Leather sheen and cardboard tape require separate view-dependent terms. | Medium for multiple materials and image UV domains. |
| Cache the exact lens map and parallelize output rows | Sensor median fell from 6.7 ms to 3.9 ms with a serial map and to 1.8 ms in the four-worker trial. The table is 11.7 MiB at 640×480 and keyed by dimensions, distortion and vignette. | Same byte truncation, indices, double interpolation order and final rounding. Verified in the combined prototype. | Low–medium. |
| Fuse distortion into primary rays and apply vignette on write | Sensor copy fell to 0.20 ms. The 151.6 ms whole-frame median versus 139.3 ms in the visual control did not show a gain. Distortion math moved into ray generation and edge clamping can repeatedly trace the same edge rays. | A single fractional ray replaces a four-sample interpolation of already truncated RGB. It changes edges, noise sampling and the order of quantization. 39.2% of pixels changed, median pre-JPEG PSNR 32.3 dB. | Medium to wire camera effects through the renderer. |
| libjpeg-turbo settings | Keep default integer DCT, 4:2:0, quality 80, default Huffman tables. On the showcase the stage was 1.10 ms, versus 1.04 with fast DCT, 1.75 with 4:4:4 and 2.67 with optimized Huffman tables. No meaningful frame-time gain. | Fast DCT changed JPEG bytes with identical input RGB, decoded PSNR 48.7 dB against default. Optimized coding changes bytes even when decoded pixels match. Quality and subsampling also change decoded pixels. | Low. |
| 320×240 and bilinear upscale after camera processing | 42.5/55.3 and 45.3/53.6 on legacy software, about 3.3×/3.9× against the short controls. | Small parts and texture frequencies blur or alias. Median pre-JPEG PSNR 30.6 dB and 63.4% of pixels changed on showcase. | Low. Reserve for opt-in fallback. |

The visual comparisons use matching poses and final RGB before JPEG unless
the row specifies decoded JPEG. PSNR uses the 8-bit range and reports the
median across the 32 showcase frames. A large value does not replace exact
RGB and JPEG checks.

## Other backends

These ranges are estimates of warmed end-to-end 640×480 time including
readback or CPU buffer conversion, the sensor and JPEG. GPU estimates assume
static buffers, a few draws or instanced draws, low-cost materials, two
directional depth maps and asynchronous transfer where the capture contract
permits it. They exclude shader compilation, startup, physics and WebSocket
delivery. The saved 135.5 ms showcase baseline is the comparison.

| Backend | Estimated 640×480 time and speed-up | Integration and dependency weight | Repeatability | Headless Linux CI |
| --- | --- | --- | --- | --- |
| Metal rasterization | 9–22 ms, about 6–15× the baseline. Rough budget of 2–10 ms for rasterization, shadows and submission, 1–4 ms for readback and RGB conversion, and 3–8 ms for the camera and JPEG. | Medium–high. Objective-C++ adapter, shader build, tessellated analytic parts, UVs, static mesh uploads and depth maps. System Metal framework and SDK on macOS, no vendored renderer. | A pinned GPU, driver and shader build can be stable across runs. Raster coverage, depth ties, tessellation and shader FP differ from software and can vary across machines. | Metal is macOS-only. Keep software on Linux. |
| Portable rasterization with OpenGL or Vulkan | 9–27 ms on M1-class GPU hardware, about 5–15× the baseline. Headless software Vulkan or GL can be substantially slower. | High. Same geometry, shading and readback work plus platform/device setup and shader packaging. bgfx adds bx, bimg and shader tooling. A header-first layer such as sokol has a smaller footprint, with backend and context support to verify for the selected release. | Expect repeatable results on a pinned runtime. Raster rules, precision, filtering and drivers make cross-device byte identity unsuitable as a contract. | Feasible with offscreen Vulkan images without a window surface, or desktop GL with an appropriate EGL context. Need to verify that the chosen wrapper supports this setup and that CI has a GPU driver or Mesa software driver. |
| Embree CPU ray tracing | Estimate roughly 1.0–1.3× over the tuned software path on these maps, about 25–38 ms on showcase if traversal improves. A mesh-heavy scene with much more time in triangle tests could improve 1.3–3× over tuned software. | Medium–high. Bridge scene geometry and instancing, keep software camera and shading, and use callbacks for analytic intersections or change their representation. Apache-2.0. The local Blender Embree 4 arm64 build is 14 MiB and links TBB. Package an optional system library and its build dependencies. | Immutable geometry and fixed builds are repeatable candidates. Float BVH/ray data, triangle edge/tie rules, SIMD dispatch and ISA differences do not preserve existing RGB or guarantee cross-machine byte identity. Double-precision analytic callbacks still depend on float broad-phase conservatism. | Yes in principle on supported Linux architectures. The observed binary exports CPU ray queries and has no window-system link dependency. Use the Linux build and a smoke test for the selected ISA. |
| Filament | Estimate 10–30 ms, about 5–14× the baseline with a warmed GPU. Generic material and render-graph overhead and synchronous readback can limit the win. | High. Separate engine, backend and shader/material tools. `gltfio` is optional if existing scene assets are uploaded directly. Use unlit/custom shader materials to reproduce the intended simple lighting or accept PBR appearance as a separate mode. | Backend, driver, tone mapping, shadows, sampling and coverage influence results. Expect a new image baseline, pinned for a given test device. | Conditional. Verify a selected build with a headless EGL or Vulkan configuration and offscreen rendering plus readback. Keep software for image regression and fallback. |

The local Metal SDK headers describe texture allocation, shared storage and
blit-to-buffer readback. Blender's local Embree library exports
`rtcIntersect1`, `rtcOccluded1`, `rtcCommitScene` and user geometry callback
registration. No local bgfx, sokol or Filament API docs were available.
Their integration and headless assessments are conditional on the selected
version and are based on the underlying render APIs. No backend was installed,
vendored or timed.

## Historical recommendations and prototype

### A. Software renderer now

1. **Index the four shadow directions for each static light.** Build a
   conservative 2D grid of projected world-space part bounds per sample.
   Traverse each candidate list with the existing double-precision any-hit
   test. Keep the original light samples, bias, range and visibility
   arithmetic. The standalone trial was about 2.1× faster on showcase
   and 2.9× on stress. Medium effort. Verify grazing, occlusion beyond the
   far limit, coplanar geometry and invalidation on map or light changes.
2. **Replace four fixed bands with bounded tiled work.** Eight tiled workers
   plus the index yielded 33 ms showcase and 39 ms stress in the short
   trial, about 4.5× faster than the short reference on both. Keep any
   scene state immutable while tiles run. Low–medium effort. Use one
   bounded executor across concurrent captures and measure the server
   path with a real capture and physics loop.
3. **Cull individual parts before exact intersection.** Keep the flat
   primary BVH and existing mesh BVHs. The tiled short run with both
   shadow and primary leaf bounds reached 25/32 ms on showcase and
   33/39 ms on stress. This is about 1.3× and 1.2× on top of the
   tiled index trial by median. Low–medium effort. Keep the current
   tie-breakers and conservative bounds.
4. **Cache exact sensor addresses, weights and gain.** Preserve both
   quantizations. Parallel sensor sampling reduced its median by about
   5 ms in the short trial. Low–medium effort. A bounded executor can
   serve both stages and cap the number of calibration tables. Keep
   libjpeg-turbo settings and procedural materials as they are.
5. **Measure the real room and close the showcase tail.** Set the acceptance
   targets at 33 ms p90 for the showcase and 67 ms p90 for stress, then
   include concurrent capture and physics. The full quiet run needs about
   11 ms of showcase p90 improvement. Measure worker completion and
   scene preparation first, then try narrower candidate lists or wider
   exact BVH traversal against that profile. Keep the same double
   intersection arithmetic and check image fixtures after each change.

The separate local prototype combines steps 1–4. Results are whole-frame
compute capacity before transport and the 30 Hz stream cap.

| Map | Full prototype median / p90 | Approx. fps at median / p90 | Median speed-up |
| --- | ---: | ---: | ---: |
| chaser-depth-obstacles | 20.6 / 26.0 ms | 49 / 39 | 3.4× |
| showcase-boxes | 24.6 / 33.7 ms | 41 / 30 | 3.7× |
| showcase | 35.4 / 44.4 ms | 28 / 23 | 3.8× |
| stress | 33.1 / 39.4 ms | 30 / 25 | 5.2× |

These are 140-frame results from the run without concurrent test commands.
An isolated 140-frame showcase repeat took 30.9/44.9 ms, or 32/22 fps.
An earlier run alongside validation took 43.1/59.0 ms on showcase and
56.0/78.8 ms on stress. The comparable short experiments demonstrate
about **39 fps median / 31 fps at p90 on showcase** and **30 fps median /
25 fps at p90 on stress**. Budget **28–32 fps median and 22–23 fps at p90
for showcase**, and **30 fps median and 25 fps at p90 for stress**, based on
the quiet full tours. The showcase meets 30 fps by median in one repeat and
misses at p90 in both full runs. A 32-pose differential check on the combined
prototype measured 15.6 ms for primary rays and flat shading and 13.5 ms
incremental for shadows, versus 28.1 and 99.0 ms in the full baseline.

The prototype preserves the four pre-JPEG regression hashes and all 140
boxes-only JPEGs against both the current renderer and the archived
pre-refactor tour. The concatenated boxes JPEG SHA-256 was
`9a5e12dbd5e2215cfa763a78ae63138adc626f7ea1e8efd996f8fc097c8a9cb8`.
Both full prototype runs also match the unmodified renderer's RGB and JPEG
tour checksums on all four maps.

| Map | RGB FNV-1a | JPEG FNV-1a |
| --- | --- | --- |
| chaser-depth-obstacles | `dba7f701d097500d` | `351278cbd08f2f35` |
| showcase-boxes | `3a44bbc9795d56b0` | `221824c342f1081c` |
| showcase | `4f3b16470c633f12` | `f4b2d7ac69947964` |
| stress | `fe63c55eaed48a6e` | `598b233761cca581` |

The local tests establish equality with this toolchain and JPEG library.
Keep the RGB fixture separate from encoding and check the matched JPEG
tour with the same encoder build. Bounds changes still need adversarial
geometry tests and checks on supported Linux builds before adoption.

### B. Alternate renderer timing

Keep software as the reference and default. Once the actual room is
available, repeat the 640×480 benchmark with its assets, capture concurrency
and the same camera contract. If the software misses 33/67 ms p90 or the
room needs significantly higher frame rates, prototype a **Metal renderer**
behind the existing interface. Budget 9–22 ms, about **45–110 fps** compute
capacity, subject to readback and profiling. Give it a new renderer ID and
separate image baselines. Rasterized shadows and analytic silhouettes are
acceptable only for users who opt into that visual mode.

Add **Embree** only if a room profile shows triangle intersection or mesh
traversal dominating after these changes, particularly when headless Linux
throughput matters. Measure with realistic mesh sizes and with analytic parts
in a hybrid scene. Defer the portable raster layer until there is a concrete
Linux GPU requirement. Filament is worth revisiting if physically based
materials become a requirement and justify its material tooling and engine
dependencies.
