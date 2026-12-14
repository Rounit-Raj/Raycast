# Android client (Phase 3, Steps 38a-38b)

Status: the app receives and validates the packet stream; it does not decode or display video yet.

## Setup

- Layout: a full-size SurfaceView. MainActivity starts PacketClient in surfaceCreated and stops it in surfaceDestroyed, matching the later decoder lifecycle.
- PacketClient (Kotlin): worker thread (network I/O is not allowed on the main thread), java.net.Socket to 127.0.0.1:5600, requires the INTERNET permission.
- Transport over USB: `adb reverse tcp:5600 tcp:5600` maps the tablet's localhost:5600 to the PC's 127.0.0.1:5600. It is lost when the USB connection drops; re-run it each session.
- Checks per packet: payload_length 1..4 MiB, reserved flag bits zero, Annex B start code, pts never backwards. Logs the first 10 packets, every keyframe and every 100th packet, then a summary (adb logcat -s Raycast:I).
- Start order: test source, then raycast-stream (waits for a client), then the app. The client does not retry.

## Verified

- No sender running (38a): surfaceCreated, surfaceChanged 3200x2136 format=4, connect succeeded, eof after 7 ms. adb reverse accepts the tablet's connection even without a PC listener, so "connected" alone proves nothing.
- Real stream (38b, HEADLESS-1, testsrc2 1280x720@60, raycast-stream 600 frames, queue 30): the tablet received 600 packets, 10 keyframes (#1, #61 ... #541), 25593556 payload bytes. The sender sent 25601356 bytes incl. headers (= payload + 600 x 13), dropped 0, max queue depth 1 of 30. No protocol error; reason=eof after 10104 ms.
- All 10 keyframe packets start with NAL 7 (SPS). The logged non-keyframe packets start with NAL 6 (SEI); only sampled packets were logged.
- Arrival time on the tablet minus pts was 54-60 ms for packets #2-#600 (#1: 70 ms) with no growth over 10 s. This is not an end-to-end latency: the offset between the tablet clock and frame-0 time is unknown.
- Sender in this run: 59.5 fps, 18.9 % of one core, latency ready -> packet median 5.15 ms.

## Open

- No decoder yet (next: MediaCodec on the SurfaceView; log SPS profile/level; confirm decoder choice with MediaCodecList on the tablet).
- Surface is 3200x2136, stream is 1920x1080: scaling/letterboxing not decided.
- No reconnect handling; USB only, Wi-Fi unmeasured.
- The tablet screen content was not checked (only headers are parsed).
