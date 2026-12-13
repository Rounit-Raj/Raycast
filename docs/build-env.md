# Build environment 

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

## Android toolchain (Step 34)
- Android Studio 2026.2.3.6-1 (AUR `android-studio`), with its bundled JDK at
  `/opt/android-studio/jbr/bin/java`
- System JDK: `jdk17-openjdk`, set as the default (`archlinux-java status` shows `java-17-openjdk`)
- SDK at `~/Android/Sdk`: platform `android-37.0`, build-tools `36.0.0`, `platform-tools`
  (adb `37.0.3-16887417`), plus emulator and system-images (unused, we test on the real tablet)
- `~/.zshrc`:
  ```bash
  export ANDROID_HOME="$HOME/Android/Sdk"
  export PATH="$ANDROID_HOME/platform-tools:$PATH"
  ```
- Decision: use the SDK `adb` everywhere. The system `android-tools` adb
  (`37.0.0p1-android-tools`) is a different build; two builds make each client restart the
  other's adb server and drop connections. `android-tools` stays installed (it also provides fastboot).

### Target device (verified over adb)
- Xiaomi Pad 7 (model code `2410CRP4CI`), Android 16, API level 36, `ro.board.platform` = pineapple
- Codec config `/vendor/etc/media_codecs_pineapple.xml` (which variant file the device loads is not verified):
  - `c2.qti.avc.decoder`: size up to 4096x2176, bitrate up to 100 Mbit/s, frame rate up to 480,
    performance point 1920x1080 = 240 fps, `adaptive-playback`, no `low-latency` feature listed
  - `c2.qti.avc.decoder.low_latency`: same limits plus `Feature low-latency`
  - `c2.qti.avc.decoder.secure` needs secure playback (not usable); software fallback `c2.android.avc.decoder`
- Our stream (1080p60, 20 Mbit/s) is inside these limits; profile/level support is not listed in this file.

### Decisions (client, starting choices, not measured)
- Decoder: try `c2.qti.avc.decoder.low_latency` by name; compare with the generic decoder plus
  `KEY_LOW_LATENCY` in Phase 4.
- `minSdk` 30 (for `KEY_LOW_LATENCY`), `targetSdk` 36 (device).

### Not yet verified
- A Gradle build with JDK 17 (JDK 17 was chosen as a safe LTS baseline, not from a compatibility table)
- Decoder behaviour in the app: `MediaCodecList` output, profile/level, effect of the low-latency options, which codec config file is loaded\n
## Build
```bash
cmake -S linux -B linux/build -G Ninja
cmake --build linux/build
./linux/scripts/virtual-display.sh up
./linux/build/raycast-probe
```
Protocol code is generated at build time from the system XML files

## Verified from tests (`linux/src/probe.cpp`)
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
- Frame timing in the pipeline
