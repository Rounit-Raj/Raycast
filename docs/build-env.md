# Build environment (verified)

## Toolchain
- g++ 16.2.1, clang++ 23.1.5
- cmake 4.5.0, ninja 1.13.2, make 4.4.1
- pkg-config 3.0.10, git 2.56.1

## Wayland
- wayland 1.26.0, wayland-protocols 1.50, wayland-scanner 1.26.0
- Present: ext-image-copy-capture-v1.xml, ext-image-capture-source-v1.xml and
  ext-foreign-toplevel-list-v1.xml under `/usr/share/wayland-protocols/staging/`
  (the first depends on the second, which depends on the third)
- Not installed: `wlr-protocols` (no wlr-screencopy XML; only needed if the ext protocol fails)

## FFmpeg development libraries
- libavcodec 63.1.102, libavutil 61.1.102, libswscale 10.1.102, libavformat 63.1.102
- `ffnvcodec` (nv-codec-headers) is not installed and is not needed: our program opens
  `h264_nvenc` through libavcodec at 1920x1080@60 with BGR0 input.

## Other
- libdrm 2.4.134, gbm 26.2.7, egl 1.5 (for a possible zero-copy path later)

## Build
```bash
cmake -S linux -B linux/build -G Ninja
cmake --build linux/build
./linux/scripts/virtual-display.sh up
./linux/build/raycast-probe
```
Protocol code is generated at build time from the system XML files (not committed).

## Verified from our own code (`linux/src/probe.cpp`)
- Connects to Hyprland and lists outputs with names, modes and positions (matches `hyprctl`).
- Binds `ext_image_copy_capture_manager_v1` and `ext_output_image_capture_source_manager_v1`.
- Opens `h264_nvenc` via libavcodec.
- `wl_output` reports an integer scale (eDP-1 showed 2 while `hyprctl` says 1.5); use
  `hyprctl` for the real scale. HEADLESS-N has an empty description.

## Decision
- Capture: `ext-image-copy-capture-v1`. Fallback: `wlr-screencopy`.
- Encode: libavcodec with `h264_nvenc`.

## Not yet verified
- A real capture session on HEADLESS-N (frame delivery, buffer formats, shm vs dmabuf)
- Frame timing in our own pipeline
