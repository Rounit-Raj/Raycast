# Raycast

Wireless extended display: a Hyprland virtual monitor on Arch Linux, streamed to an Android tablet.

Pipeline: virtual monitor -> capture -> H.264 encode -> network -> Android (MediaCodec) decode and display.

## Layout
- `linux/`: C++ / CMake sender
- `android/`: Kotlin receiver
- `docs/`: notes and decisions

## Roadmap
1. Virtual display
2. Local capture
3. Basic streaming
4. Low-latency pipeline
5. Instrumentation
6. Adaptive streaming
7. Connection management
8. Input / UX

First target: 1080p60.
