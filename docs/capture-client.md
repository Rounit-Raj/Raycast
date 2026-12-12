# Capture client measurements (Phase 2, Steps 17-29)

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
- Expected but not verified: XRGB8888 corresponds to ffmpeg `bgr0`.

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

## Decisions so far
- Do not use the damage rect to decide what to encode.
- The streamer needs its own frame pacing (re-send the last frame when the compositor sends none).
- No per-pixel CPU work on every 1080p60 frame.
- Feed the captured XRGB frames to `h264_nvenc` as `bgr0` without a CPU colour conversion.
- Cursor handling (painted into the video or sent separately) is undecided.

## Open
- Cause of the 36-73 ms stalls at 60 fps.
- Cause of the idle repaints and of their irregular timing.
- 30 fps source gave 235 frames in 4.91 s with wf-recorder (48 fps): unexplained.
- Cost of the real path (our own client handing the shm buffer to NVENC), low-latency encoder
  settings, DMA-BUF import, and Intel VAAPI against `/dev/dri/renderD129` (untested).
- Why Hyprland needs about 24 % of a core to composite a 720p60 window on the virtual output.
- All tests used a 1280x720 window on a 1080p output; 1920x1080 content at 60 fps is untested.
