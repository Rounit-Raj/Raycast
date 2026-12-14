# Android client

Status: the app receives and validates the packet stream, decodes it with MediaCodec (H.264, hardware) and renders it to the SurfaceView. Over USB, 600 of 600 packets were rendered with no errors or stalls.

## Setup

- Layout: a full-size SurfaceView. MainActivity starts PacketClient in surfaceCreated and stops it in surfaceDestroyed, matching the decoder lifecycle.
- PacketClient (Kotlin): worker thread (network I/O is not allowed on the main thread), java.net.Socket to 127.0.0.1:5600, requires the INTERNET permission. Packets are handed to a PacketSink interface (the decoder implements it).
- Transport over USB: `adb reverse tcp:5600 tcp:5600` maps the tablet's localhost:5600 to the PC's 127.0.0.1:5600. It is lost when the USB connection drops or the PC reboots; re-run it each session.
- Checks per packet: payload_length 1..4 MiB, reserved flag bits zero, Annex B start code, pts never backwards. Logs the first 10 packets, every keyframe and every 100th packet, then a summary (adb logcat -s Raycast:I).
- Start order: test source, then raycast-stream (waits for a client), then the app. The client does not retry.

## Decoder

- H264Decoder.kt: MediaCodec AVC decoder configured with the SurfaceView's surface, so decoded frames go to the display without a copy into app memory. KEY_LOW_LATENCY=1 is set.
- No separate codec-config (CSD) buffer is sent: the SPS/PPS arrive in-band at the start of every keyframe (all keyframes start with NAL 7), and the decoder configures itself from the stream.
- Threads: input is queued from the network thread (via PacketSink); output is drained on its own thread, so a slow display does not block the socket reader.
- Chosen decoder: c2.qti.avc.decoder, hardware (hw=true); lowLatencyFeature=false for that codec.
- Output format: 1920x1080 crop inside 1920x1088 buffers (16-pixel macroblock alignment), color format 2130708361 (surface). The output format shows frame-rate=30, which the app does not set.

## Verified

- No sender running: surfaceCreated, surfaceChanged 3200x2136 format=4, connect succeeded, eof after 7 ms. adb reverse accepts the tablet's connection even without a PC listener, so "connected" alone proves nothing.
- Packet stream only (HEADLESS-1, testsrc2 1280x720@60, raycast-stream 600 frames, queue 30): the tablet received 600 packets, 10 keyframes (#1, #61 ... #541), 25593556 payload bytes. The sender sent 25601356 bytes incl. headers (= payload + 600 x 13), dropped 0, max queue depth 1 of 30. No protocol error; reason=eof after 10104 ms.
- All keyframe packets start with NAL 7 (SPS). The logged non-keyframe packets start with NAL 6 (SEI); only sampled packets were logged.
- Arrival time on the tablet minus pts was 54-60 ms for packets #2-#600 (#1: 70 ms) with no growth over 10 s. This is not an end-to-end latency: the offset between the tablet clock and frame-0 time is unknown.
- With decoder: queued 600, rendered 600, stalls 0, errors 0, pts_lookup_missing 0. Rendered frame #100 at 1715 ms, #600 at 10052 ms. Queue-to-output time on the tablet: median 12.7 ms, p95 17.5 ms, max 54.9 ms. Tablet payload bytes = sender bytes minus headers, dropped 0; sender 59.8 fps.
- The picture looked correct on the tablet (visual check only, nothing measured).
- Sender in these runs: about 59.5-59.8 fps, 18.9 % of one core, latency ready -> packet median about 5.1 ms.

## Open

- Surface is 3200x2136, stream is 1920x1080: how the picture is scaled (stretch vs letterbox) has not been looked at or decided.
- KEY_LOW_LATENCY effect is unverified (the codec reports lowLatencyFeature=false).
- Two error lines from the app's process (tag .rounit.raycast) appear in logcat: "Invalid resource ID 0x00000000" and "Failed to query component interface for required system resources: 6". Cause not identified.
- No reconnect handling; USB only, Wi-Fi unmeasured.
