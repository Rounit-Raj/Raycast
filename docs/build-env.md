# Build environment (verified from command output)

## Toolchain
- g++ 16.2.1, clang++ 23.1.5
- cmake 4.5.0, ninja 1.13.2, make 4.4.1
- pkg-config 3.0.10, git 2.56.1

## Wayland
- wayland 1.26.0, wayland-protocols 1.50, wayland-scanner 1.26.0
- Present: `/usr/share/wayland-protocols/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml`
  and `.../ext-image-capture-source/ext-image-capture-source-v1.xml`
- Not installed: `wlr-protocols` (so no wlr-screencopy XML on disk)

## FFmpeg development libraries (found by pkg-config)
- libavcodec 63.1.102, libavutil 61.1.102, libswscale 10.1.102, libavformat 63.1.102
- `ffnvcodec` (nv-codec-headers) not found. Probably not needed to link against an FFmpeg that
  already has h264_nvenc built in; to be confirmed by a build test.

## Other
- libdrm 2.4.134, gbm 26.2.7, egl 1.5 (for a possible zero-copy path)

## Decision (capture and encode from C++)
- Capture: `ext-image-copy-capture-v1` (advertised by Hyprland, XML already installed).
  Fallback: `wlr-screencopy` (needs wlr-protocols).
- Encode: libavcodec with `h264_nvenc`.
- Both are unverified from our own code; the next step builds a test client.
