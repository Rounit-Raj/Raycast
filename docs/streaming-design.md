# Streaming design (Phase 3, Step 33)

Status: sender (linux/src/stream.cpp) and reference receiver (linux/tools/raycast_recv.py) built; loopback test and slow-receiver overflow test passed.

## Verified (from raycast-enc2 and raycast-stream runs, HEADLESS-1, testsrc2 1280x720@60, 600 frames)

- enc2: 59.3 fps, 17.6 % of one core, latency ready -> packet median 5.16 ms (p95 6.02, max 16.38).
- Packet sizes: file 25600045 bytes (about 42.7 KB per packet on average); three largest 79613, 82409, 89031 bytes. This is test-pattern content only, not a real desktop.
- GOP: `gop_size = fps` gives 10 keyframes in 600 frames (ffprobe keyframe flags = 10).
- NAL counts in the Annex B file: type 1 = 590, type 5 (IDR) = 10, type 6 (SEI) = 610, type 7 (SPS) = 10, type 8 (PPS) = 10.
- NAL order: every one of the 10 IDR slices is preceded by the identical sequence SPS, PPS, SEI, SEI (7, 8, 6, 6, 5); the stream opens with it. The SEI count fits 590 x 1 + 10 x 2 = 610 (SEI contents not inspected).
- File writes on the capture thread stalled capture (enc.cpp A/B test); moving encode to a worker thread removed that (enc2).
- Loopback sender test (raycast-stream, 600 frames, queue 30, receiver in connect mode): 600 packets, 10 keyframes, no protocol error, first pts 0, last pts 9997758 us, pts never backwards. Payload bytes received 25718803 = bytes encoded; bytes sent 25726603 = encoded + 600 x 13. ffprobe of the received file: 600 packets, 1920x1080. 59.9 fps, 17.8 % of one core, latency ready -> packet median 5.15 ms (p95 5.94, max 7.51), send call mean 0.09 ms (max 0.19), max queue depth 1 of 30, 0 dropped.
- Every keyframe AVPacket carries SPS/PPS before the IDR slice: the receiver rejects keyframe packets that do not start with SPS and rejected none.
- Loopback only: says nothing about Wi-Fi, TCP congestion or head-of-line blocking.
- Encoder output (one-frame raycast-stream run, ffprobe on the received file): h264, profile High, level 4.2 (ffprobe level 42), 1920x1080, yuv420p. These are h264_nvenc defaults; the code sets no profile or level. Keyframe packet: 80297 payload bytes, 80310 sent incl. header (80297 + 13), no protocol error. The tablet decoder (c2.qti.avc.decoder) decoded a full stream of this kind with 0 errors (Step 39).
- 1600x1068@60 to the tablet (600 frames, adb reverse localhost, not Wi-Fi; test pattern = ffplay testsrc2 window, so the picture is not a real desktop): sender 59.9 fps, 20.52 Mbit/s, 0 dropped, latency ready -> packet median 4.66 ms (p95 7.36, max 19.75); ffprobe High level 4.2, 1600x1068. Tablet c2.qti.avc.decoder: queued=600 rendered=600 stalls=0 errors=0, in->out median 11654 us (p95 16176, max 45980). The two black bars seen on the tablet are ffplay letterboxing its 16:9 video inside its window (cropdetect on the window area: 3044:1716:0:166 vs 1712:168 predicted), not the app.
- Slow-receiver run (receiver sleeping 50 ms per packet, queue 30, 600 frames): capture and encode unaffected (59.7 fps, latency ready -> packet median 5.18 ms, p95 6.21; present gaps 594 <=20 ms, 5 in 20-25 ms, 0 above 25 ms) while one send() call blocked for up to 1260 ms (mean 35.26 ms). Queue reached 30 of 30; 319 packets dropped in 6 runs, 281 sent (281 + 319 = 600); the receiver got 281 packets (7 keyframes, 12622517 payload bytes), pts never backwards, last pts 9434255 us. ffmpeg decode of the received file: exit 0, empty log; ffprobe: 281 frames. Dropping until the next keyframe resumes cleanly.

## Decisions

- Threads: capture -> encoder thread -> bounded queue -> sender thread. A blocking send() must not stall the encoder.
- Transport: TCP first (simple, lossless), TCP_NODELAY on so small packets are not held by Nagle's algorithm.
- Framing: TCP has no message boundaries, so every packet gets a header. Payload is H.264 Annex B.

```
Header size: 13 bytes
Byte order: little-endian

Offset  Size  Field
0       4     payload_length (u32)
4       8     pts (i64, microseconds since the first frame's capture-ready time)
12      1     flags (bit 0 = keyframe)

Payload: payload_length bytes of H.264 Annex B data.
```

- Reserved flag bits must be zero. A set reserved bit is a protocol error: the receiver closes the connection.
- MAX_PAYLOAD = 4 MiB (4194304 bytes). A larger payload_length is a protocol error: the receiver closes the connection. Revisit if the bitrate changes.
- Receiver must handle partial reads and must validate payload_length before allocating.
- payload_length of 0 is a protocol error (a packet always carries data).
- Payload consistency, checked by the receiver: it must start with an Annex B start code, the keyframe flag must match the presence of an IDR slice (NAL type 5), and a keyframe packet must start with SPS (NAL type 7).
- No magic number, version, checksum or extra metadata for now. Add them only if stream resynchronization, protocol negotiation or corruption detection is needed (for example when moving to UDP).
- pts: the encoder-side AVPacket pts stays the frame index (drain() uses it to index ready_time[]). The sender converts it to microseconds using ready_time. This is capture-arrival time, not display time.
- Implemented in linux/src/stream.cpp: the PC listens (127.0.0.1:5600 for now) and the receiver connects; one packet = one buffer (header + payload) = one send() call; default queue capacity 30 packets; capture starts after the client connects and stops if it disconnects.
- Overflow policy (implemented, verified in the slow-receiver run): when the bounded queue is full, drop packets until the next keyframe, because dropping a P-frame corrupts the following frames until then. Each keyframe is preceded by SPS and PPS, so resuming at one is self-contained.
- Virtual monitor size: the tablet panel is 3200x2136 (400:267) and a SurfaceView stretches the video to fill it, so a 1920x1080 stream is distorted (1.667x horizontal, 1.978x vertical). Decision: create the virtual monitor at the tablet's aspect ratio instead of scaling in the app. Default is now 1600x1068@60 (exactly half the panel, 2.0x on both axes); virtual-display.sh default changed, RAYCAST_MODE overrides it. Orientation lock and system bars on the tablet are not handled yet.

## Proposed (not yet confirmed or tested)

- A newly connected receiver is sent packets starting at the next keyframe.

## Open

- Queue capacity: default 30 packets (0.5 s at 60 fps), not tuned; tune with Wi-Fi measurements.
- TCP head-of-line blocking and latency spikes: measure with real scrolling and animation.
- Capture is damage-driven: no frame arrives on a static screen; testsrc2 will not expose this. Handle before Phase 3 ends.
- Overflow policy refinement (not decided): a keyframe that arrives while the queue is still full is dropped too, which extends the gap by up to one GOP (slow-receiver run: 7 of 10 keyframes delivered). Alternative: flush the stale queue when a keyframe arrives. Decide with Wi-Fi measurements.
- End-to-end latency under congestion is unmeasured: besides the 30-packet queue, the kernel socket send buffer holds data; its size and effect are not measured (SO_SNDBUF is a candidate to limit it).
