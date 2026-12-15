# Android client

Status: the app receives and validates the packet stream, decodes it with MediaCodec (H.264, hardware) and renders it to the SurfaceView. Over USB, in two runs of 600 frames, every packet was rendered with no errors or stalls.

## Setup

- Layout: a full-size SurfaceView. MainActivity starts PacketClient in surfaceCreated and stops it in surfaceDestroyed, matching the decoder lifecycle.
- PacketClient (Kotlin): worker thread (network I/O is not allowed on the main thread), java.net.Socket to 127.0.0.1:5600, requires the INTERNET permission. Packets are handed to a PacketSink interface (the decoder implements it).
- Transport over USB: `adb reverse tcp:5600 tcp:5600` maps the tablet's localhost:5600 to the PC's 127.0.0.1:5600. It is lost when the USB connection drops or the PC reboots; re-run it each session.
- Checks per packet: payload_length 1..4 MiB, reserved flag bits zero, Annex B start code, pts never backwards. Logs the first 10 packets, every keyframe and every 100th packet, then a summary (adb logcat -s Raycast:I).
- Sender: `./linux/build/raycast-stream HEADLESS-1 5600 600 60 30` from the repo root (the binary is not on PATH). It waits for a client.
- Start order: test source, then raycast-stream, then the app. The client does not retry.
- To attribute a log line to a process or thread, use `adb logcat -d -v threadtime` (adds PID and TID).

## Decoder

- H264Decoder.kt: MediaCodec AVC decoder configured with the SurfaceView's surface, so decoded frames go to the display without a copy into app memory. KEY_LOW_LATENCY=1 is set.
- No separate codec-config (CSD) buffer is sent: the SPS/PPS arrive in-band at the start of every keyframe (all keyframes start with NAL 7), and the decoder configures itself from the stream.
- Threads: input is queued from the network thread (via PacketSink); output is drained on its own thread, so a slow display does not block the socket reader.
- Chosen decoder: c2.qti.avc.decoder, hardware (hw=true); lowLatencyFeature=false for that codec.
- Output format: for the 1920x1080 stream, 1920x1080 crop inside 1920x1088 buffers; for the 1600x1068 stream, 1600x1068 crop (crop-right=1599, crop-bottom=1067) inside 1600x1072 buffers. Both follow 16-pixel macroblock alignment of the height. Color format 2130708361 (surface). The output format also contains a frame-rate field (30 in one run, 1 in others). The app does not set it, so do not rely on it.

## Verified

- No sender running: surfaceCreated, surfaceChanged 3200x2136 format=4, connect succeeded, eof after 7 ms. adb reverse accepts the tablet's connection even without a PC listener, so "connected" alone proves nothing.
- Packet stream only (HEADLESS-1, testsrc2 1280x720@60, raycast-stream 600 frames, queue 30): the tablet received 600 packets, 10 keyframes (#1, #61 ... #541), 25593556 payload bytes. The sender sent 25601356 bytes incl. headers (= payload + 600 x 13), dropped 0, max queue depth 1 of 30. No protocol error; reason=eof after 10104 ms.
- All keyframe packets start with NAL 7 (SPS). The logged non-keyframe packets start with NAL 6 (SEI); only sampled packets were logged.
- Arrival time on the tablet minus pts was 54-60 ms for packets #2-#600 (#1: 70 ms) with no growth over 10 s. This is not an end-to-end latency: the offset between the tablet clock and frame-0 time is unknown.
- With decoder, first run: queued 600, rendered 600, stalls 0, errors 0, pts_lookup_missing 0. Rendered frame #100 at 1715 ms, #600 at 10052 ms. Queue-to-output time on the tablet: median 12.7 ms, p95 17.5 ms, max 54.9 ms. Sender 59.8 fps, dropped 0.
- With decoder, repeat run (threadtime log): 600 packets, 10 keyframes, 25791323 payload bytes, elapsed 10057 ms, queued 600, rendered 600, stalls 0, errors 0, pts_lookup_missing 0. Queue-to-output median 12.9 ms, p95 17.0 ms, max 41.5 ms.
- The picture looked correct on the tablet (visual check only, nothing measured).
- Sender in the first runs: about 59.5-59.8 fps, 18.9 % of one core, latency ready -> packet median about 5.1 ms.
- Scaling: a 1920x1080 stream on the 3200x2136 surface filled the screen with no bars and no crop, so the SurfaceView stretches it (1.667x horizontal, 1.978x vertical, deduced from the geometry; the shape distortion itself was not measured). Decision: no scaling in the app; the virtual monitor defaults to 1600x1068@60 (same 400:267 ratio, exactly 2.0x on both axes). See docs/streaming-design.md.
- 1600x1068 test pattern (ffplay testsrc2 window, 600 frames): sender 59.9 fps, latency ready -> packet median 4.66 ms, tablet queued 600, rendered 600, errors 0. The two black bars seen came from ffplay letterboxing its 16:9 window inside the 400:267 monitor (cropdetect on the tablet screenshot), not from the app.
- 1600x1068 terminal text test (kitty and the ffplay window on HEADLESS-1, 1800 frames, 30 s). Sender: 59.8 fps, 57691516 encoded bytes (15.33 Mbit/s), 57714916 incl. headers (= encoded + 1800 x 13), dropped 0, max queue depth 1 of 30, latency ready -> packet median 4.43 ms, p95 6.18 ms, max 30.92 ms, 16.3 % of one core. Tablet: 1800 packets, 30 keyframes (one per 60 packets), payload 57691516 bytes (equal to the sender's encoded bytes), rendered 1800, stalls 0, errors 0, pts_lookup_missing 0, queue-to-output median 11.5 ms, p95 19.5 ms, max 57.0 ms. Text was readable on the tablet and judged fine at this resolution (visual check only, nothing measured).
- System bars: with enableEdgeToEdge() alone the status bar was drawn over the top of the picture (the surface is the full 3200x2136). MainActivity.hideSystemBars() hides the system bars (WindowInsetsControllerCompat, BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE). On the tablet the status bar is hidden and appears on a swipe from the top edge (visual check only; whether it hides again by itself was not reported).
- Orientation lock is ignored on the tablet: device API 36, app targetSdk 37. With android:screenOrientation="sensorLandscape" (new APK confirmed by lastUpdateTime before the test) rotating to portrait still gave surfaceChanged 2136x3200. Per the Android docs the opt-out is removed at targetSdk 37, so the app must handle any window size. The lock was reverted, not committed.
- Rotation is handled by letterboxing: AspectRatioSurfaceView fits the largest 1600:1068 rectangle in the window on a black background (landscape 3200x2136, portrait 2136x1425). The ratio is hardcoded and must follow the virtual-display.sh mode. Live 600-frame stream in portrait: bars above and below, picture centered, text undistorted, decoder queued 600 rendered 600 errors 0 stalls 0.

## Known log noise (traced, not caused by our code as far as logs show)

- `E .rounit.raycast: Invalid resource ID 0x00000000.` On the app's main thread during startup, before surfaceCreated and before the decoder exists. com.android.settings logs the identical line on launch, so it is a platform message on this device, not specific to this app. Exact cause not identified.
- `E .rounit.raycast: Failed to query component interface for required system resources: 6`. Logged from a non-main thread of the app during codec creation, right after the vendor codec service logs `heap param ... is not found` and `[avcD_47] Failed to query parameters`, and before MediaCodec reaches CONFIGURED. Decoding is unaffected (600 of 600 rendered). Meaning of the `6` not identified.

## Open

- Sharpness: the picture is a 2x upscale of 1600x1068, so text is as sharp as a 1600x1068 screen. Rendering at 3200x2136 with Hyprland scale 2 (SCALE in virtual-display.sh) is untried; encoder size limit, bitrate and latency at that size are not checked.
- KEY_LOW_LATENCY effect is unverified (the codec reports lowLatencyFeature=false).
- No reconnect handling: a surface change (rotation) recreates the surface and starts a new PacketClient that does not retry; with no sender it got eof after 6 ms with 0 packets. Rotation during a running stream is untested. USB only, Wi-Fi unmeasured.
- A surfaceChanged 1155x2062 was logged once (14:39:25) and went back to 3200x2136 5 s later. It is not a rotation (rotation gives 2136x3200); the trigger is not identified (a window resize is a guess, untested).
