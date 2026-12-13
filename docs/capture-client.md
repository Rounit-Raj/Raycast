# Capture client measurements (Phase 2, Steps 17-31)

Tool: `linux/src/snap.cpp` (`raycast-snap`), a C++ client for `ext-image-copy-capture-v1` with
`ext-output-image-capture-source-v1`, capturing into a `wl_shm` buffer.

Usage: `raycast-snap [output-name] [out.ppm] [repeats] [mode]`
- `output-name`: default is the first `HEADLESS-*` output
- `repeats`: frames to capture after frame 1
- `mode`: `fast` = no per-frame work, measures the raw delivery rate; anything else = per-frame
  damage, presentation interval and pixel diff against the previous frame, with its timing

Environment: Hyprland 0.57.2 (Lua config), wayland-protocols 1.50, Intel Raptor Lake-P UHD +
NVIDIA RTX 5050 Max-Q. Virtual output `HEADLESS-N`: 1920x1080, scale 1, refresh rate 60.00000 Hz
(from `hyprctl monitors -j`). The session is created with `options=0`, so cursors are not painted
into frames (`paint_cursors` is bit 1 of the options bitfield; checked in the protocol XML).

## Test setup
- Moving content: `ffplay -f lavfi -i testsrc2=size=1280x720:rate=60 -window_title raycast-test`
  moved to the virtual output with
  `hyprctl eval 'hl.dispatch(hl.dsp.window.move({ monitor = "HEADLESS-N" }))'`
- A window opened directly on the virtual output:
  `hyprctl dispatch 'hl.dsp.exec_cmd("kitty -e watch -n 0.2 date", { monitor = "HEADLESS-1" })'`
- `hl.dsp.focus({ monitor = "HEADLESS-1" })` returned `ok` but did not move focus on this setup.

## Offered formats and device
- shm: ARGB8888, XRGB8888. DMA-BUF: AR24 and XR24, 6 modifiers each.
- The advertised DMA-BUF device is dev_t 226:129, which `drmGetDeviceFromDevId` maps to
  `/dev/dri/card2` and `/dev/dri/renderD129`, PCI 0x8086:0xa7a8 (Intel iGPU).
- The protocol says the node type (primary or render) is unspecified and `dev_t` values must not
  be compared for equality; compare device paths instead.

## Delivery is damage-driven, and the damage rect is not usable
- Idle output (nothing drawing on it): the first frame of every fresh session was ready in
  20-36 ms. Later frames came at irregular gaps from about 7 ms to several seconds: second-frame
  waits in 5 fresh sessions were 2.4-9.5 s, and one run timed out at 10 s with no frame.
  The cause of the idle frames is not identified.
- The presentation-time interval matched the wait time within about 5 ms, so the measured gap is
  the compositor's update interval, not capture overhead.
- Every frame reported damage = 1 rect covering 0,0 1920x1080, including idle frames and frames
  where only 48-113 pixels (0.002-0.005 %) really changed. The rect is not a change signal.
- Pixel diff against the previous frame: 15 of 15 idle frames were identical. With a redrawing
  window (`watch -n 0.2 date`), 6 of 15 frames changed (48-113 pixels, max channel delta 151).

## Sustained 60 fps (ffplay testsrc2 1280x720@60 on the virtual output)
| mode | result |
|------|--------|
| fast (shm, no per-frame work), 4 runs of 600 frames | 59.5-60.0 fps, median interval 16.66 ms |
| fast, 900 frames | 59.9 fps |
| full (pixel diff + copy) | 30.4 fps, median interval 33.33 ms |

- Full mode: diff + copy cost 13.84 ms mean (median 13.55, p95 18.07, max 26.77) per 1080p frame.
  That exceeds the 16.67 ms frame budget once request latency is added, and the rate halves.
- Fast mode still showed 1-2 intervals of 36-73 ms (2-4 frames) per run. The cause is not
  identified (compositor, ffplay or system); the client does no per-frame work in this mode.

## CPU (single 5 s samples, from `/proc/<pid>/stat`)
- Idle desktop, hands off: Hyprland about 0.5-2 % of one core.
- With the 60 fps test window and no capture: Hyprland 24 %.
- With `raycast-snap` in fast mode capturing at 60 fps: Hyprland 28 %, `raycast-snap` 1 %.
  Fast mode does not read the pixels. Phase 2 wf-recorder figures for comparison: wf-recorder
  31 %, Hyprland 29 % without and 26 % with recording.

## Encoder input formats (ffmpeg `-h encoder=...`)
- `h264_nvenc`: yuv420p nv12 p010le yuv444p ... bgr0 bgra rgb0 rgba x2rgb10le x2bgr10le gbrp ... cuda
- `h264_vaapi`: vaapi (hardware surfaces only)
- XRGB8888 corresponds to ffmpeg `bgr0`: verified in Step 30 (see the section on the real path).

## Cost of feeding frames to NVENC (`ffmpeg -benchmark`, 600 blank 1080p frames from /dev/zero)
h264_nvenc with default settings, run as fast as possible; the numbers include reading the
frames from /dev/zero and ffmpeg's rawvideo handling. Blank frames, so only CPU and throughput
are meaningful.

| input | CPU (user + system) | per frame | at 60 fps | throughput |
|-------|---------------------|-----------|-----------|------------|
| `bgr0` direct, run 1 | 2.786 s | 4.64 ms | about 28 % of a core | 344 fps |
| `bgr0` direct, run 2 | 2.927 s | 4.88 ms | about 29 % of a core | 333 fps |
| `nv12` (no conversion needed) | 1.455 s | 2.43 ms | about 15 % of a core | 495 fps |
| `bgr0` converted to `nv12` by ffmpeg (swscale) | 9.948 s | 16.58 ms | about 99 % of a core | 377 fps |

- Direct RGB input cost about 3.5 times less CPU than converting to NV12 on the CPU first
  (the conversion run kept about 6 cores busy to reach 377 fps). One run each for nv12 and the
  conversion; the two direct runs differ by about 5 %.
- wf-recorder's 31 % (Phase 2) is close to the direct RGB figure here. How wf-recorder passes
  frames to the encoder was not checked.

## Real path: capture + NVENC in one client (Steps 30-31)
`raycast-enc` (Step 30, `linux/src/enc.cpp`) and `raycast-enc2` (Step 31, `linux/src/enc2.cpp`)
capture the virtual output (1920x1080, XRGB8888, shm) with the capture code of `raycast-snap` and
encode it with `h264_nvenc` through libavcodec. The shm buffer is passed as `bgr0` with no copy
and no colour conversion. Encoder settings: preset p1, tune ll, zerolatency=1, 20 Mbit/s, GOP 60,
no B-frames. Source: ffplay testsrc2 1280x720@60 on the virtual output. Each run is 600 frames.
CPU is process user + system time (all threads) over the frame loop. "Gaps" are presentation
intervals of 25-50 ms (compositor timestamps) among the 599 intervals of a run. Latency is
`send_frame` to packet for `enc` and frame ready to packet for `enc2`.

| configuration | runs | fps | process CPU | latency median | gaps per 600 |
|---------------|------|-----|-------------|----------------|--------------|
| `enc`, default nvenc delay, output file | 7 | 58.2-59.6 | 16.6-17.2 % | 35.95-36.10 ms (4 runs) | 4-16 |
| `enc`, default nvenc delay, `/dev/null` | 4 | 59.1-59.7 | 16.6-16.9 % (3 runs) | 36.01 ms (1 run) | 2-7 |
| `enc`, `delay=0`, `/dev/null` | 2 | 34.7 and 51.2 | n/a | 5.06 and 5.09 ms | 436 and 101 |
| `enc2`, `delay=0`, `/dev/null` | 3 | 59.7-59.8 | 17.2-17.3 % | 5.19-5.22 ms | 0, 0, 0 |
| `enc2`, `delay=0`, output file | 3 | 59.9 | 17.3-17.8 % | 5.09-5.17 ms | 0, 0, 0 |

First-frame latency: 48.5-53.4 ms with the default delay, 7.5-8.2 ms with `delay=0` in `enc`,
9.3-10.9 ms in `enc2`.

Hyprland CPU (5 s samples of `top`, first sample ignored, `enc` with default delay, output file):
9.4 % with ffplay and no capture, 22.5 and 21.3 % while capturing and encoding, 8.4, 8.2 and
7.2 % afterwards: about 13 points of one core more while capturing. Not measured with `enc2`.

- **Latency:** the nvenc option `delay` defaults to INT_MAX and is separate from `zerolatency`.
  With the default, a packet came out about 2 frame intervals (36 ms) after `send_frame`. With
  `delay=0` the encode (including the upload of the 8 MB frame) happens inside `send_frame` and
  takes about 5 ms.
- **Single thread with `delay=0` lost frames** (`enc`: 51.2 and 34.7 fps in two runs). Capture
  wait median was 11.65 ms (16.67 ms frame interval minus about 5 ms of work before the next
  capture request) with p95 28.4 ms. This fits a late capture request missing the next frame; the
  mechanism inside the compositor was not checked.
- **`enc2` design:** two shm buffers, the next capture is requested right after a frame is ready,
  encoding runs on a worker thread. Capture wait median 16.6 ms, buffer wait (encoder behind)
  median 0.00 ms (max 0.11 ms), queue wait median 0.06 ms, no gaps in 6 runs.
- **Zero-copy safety:** with `delay=0` the ready-to-packet latency (median 5.1-5.2 ms) equals
  queue wait plus `send_frame` (median 5.1 ms), so the packet exists when `send_frame` returns and
  NVENC is done with the shm buffer before it is handed back to the compositor.
- **File output** on the capture thread added stalls in `enc` (at least 4 gaps in 7 of 7 file
  runs, at most 3 in the 3 `/dev/null` pair runs). With `enc2` the file write is on the encoder
  thread and gave no gaps. Disk against tmpfs was not tested.
- **Colour mapping:** a solid red source decoded to 252 0 0 and solid blue to 0 0 252, so
  `XRGB8888` -> `bgr0` has no red/blue swap. Frame 300 of an `enc2` file looked clean (rainbow
  line unbroken, checkerboard intact, no tear lines) in a screenshot.

## Decisions so far
- Do not use the damage rect to decide what to encode.
- The streamer needs its own frame pacing (re-send the last frame when the compositor sends none).
- No per-pixel CPU work on every 1080p60 frame.
- Feed the captured XRGB frames to `h264_nvenc` as `bgr0` without a CPU colour conversion.
- Capture into two shm buffers and request the next frame immediately after one is ready; encode on a
  separate thread (`enc2.cpp`).
- `h264_nvenc` settings: preset p1, tune ll, zerolatency=1, `delay=0`.
- File or network output must not run on the capture thread.
- Cursor handling (painted into the video or sent separately) is undecided.

## Open
- Cause of the 36-73 ms stalls at 60 fps seen in the earlier runs; `enc2` showed none in 6 runs, but the
  cause was not identified.
- Cause of the idle repaints and of their irregular timing.
- 30 fps source gave 235 frames in 4.91 s with wf-recorder (48 fps): unexplained.
- DMA-BUF import, Intel VAAPI against `/dev/dri/renderD129` (untested), the network sender and
  Hyprland CPU while running `enc2`.
- Why Hyprland needed about 24 % of a core to composite a 720p60 window on the virtual output in the
  earlier measurement, while the Step 30 session measured 7-11 % without capture.
- All tests used a 1280x720 window on a 1080p output; 1920x1080 content at 60 fps is untested.

## Step 32: Hyprland CPU cost while capturing with raycast-enc2

Method: `linux/scripts/hypr-cpu.sh base|enc`. `top -b -n 7 -d 5` on the Hyprland PID; the first sample is discarded and the
mean of samples 3-7 is taken. The encoder starts at t=5 s and runs 1800 frames at 60 fps (30 s), so samples 3-7 lie fully
inside the encoding window. Setup: HEADLESS-1 (1920x1080), one ffplay testsrc2 1280x720@60 window on it.

| Run | Hyprland CPU |
|---|---|
| baseline (no capture) | 7.6 % |
| raycast-enc2 running | 22.7 % |
| difference | +15.1 points of one core |

raycast-enc2 in the same run: 60.0 fps, 1800 packets, 17.4 % of one core, latency ready->packet median 5.11 ms,
0 present intervals above 25 ms, buffer wait 0.00 ms (encoder never behind).

Not verified: which part of Hyprland's added cost is responsible (shm copy, damage tracking, rendering); run-to-run
variance (one run per mode).
