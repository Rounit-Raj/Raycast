# Streaming design (Phase 3, Step 33)

Status: design only, nothing built yet.

## Verified (from raycast-enc2 runs, HEADLESS-1, testsrc2 1280x720@60, 600 frames)

- enc2: 59.3 fps, 17.6 % of one core, latency ready -> packet median 5.16 ms (p95 6.02, max 16.38).
- Packet sizes: file 25600045 bytes (about 42.7 KB per packet on average); three largest 79613, 82409, 89031 bytes. This is test-pattern content only, not a real desktop.
- GOP: `gop_size = fps` gives 10 keyframes in 600 frames (ffprobe keyframe flags = 10).
- NAL counts in the Annex B file: type 1 = 590, type 5 (IDR) = 10, type 6 (SEI) = 610, type 7 (SPS) = 10, type 8 (PPS) = 10.
- NAL order: every one of the 10 IDR slices is preceded by the identical sequence SPS, PPS, SEI, SEI (7, 8, 6, 6, 5); the stream opens with it. The SEI count fits 590 x 1 + 10 x 2 = 610 (SEI contents not inspected).
- File writes on the capture thread stalled capture (enc.cpp A/B test); moving encode to a worker thread removed that (enc2).

## Decisions

- Threads: capture -> encoder thread -> bounded queue -> sender thread. A blocking send() must not stall the encoder.
- Transport: TCP first (simple, lossless), TCP_NODELAY on so small packets are not held by Nagle's algorithm.
- Framing: TCP has no message boundaries, so every packet gets a header. Payload is H.264 Annex B.
Header size: 13 bytes
Byte order: little-endian

Offset Size Field
0 4 payload_length (u32)
4 8 pts (i64, microseconds since the first frame's capture-ready time)
12 1 flags (bit 0 = keyframe)

Payload: payload_length bytes of H.264 Annex B data.


- Reserved flag bits must be zero. A set reserved bit is a protocol error: the receiver closes the connection.
- MAX_PAYLOAD = 4 MiB (4194304 bytes). A larger payload_length is a protocol error: the receiver closes the connection. Revisit if the bitrate changes.
- Receiver must handle partial reads and must validate payload_length before allocating.
- payload_length of 0 is a protocol error (a packet always carries data).
- Payload consistency, checked by the receiver: it must start with an Annex B start code, the keyframe flag must match the presence of an IDR slice (NAL type 5), and a keyframe packet must start with SPS (NAL type 7).
- No magic number, version, checksum or extra metadata for now. Add them only if stream resynchronization, protocol negotiation or corruption detection is needed (for example when moving to UDP).
- pts: the encoder-side AVPacket pts stays the frame index (drain() uses it to index ready_time[]). The sender converts it to microseconds using ready_time. This is capture-arrival time, not display time.

## Proposed (not yet confirmed or tested)

- Queue overflow policy: when the bounded queue is full, drop packets until the next keyframe, because dropping a P-frame corrupts the following frames until then. Each keyframe is preceded by SPS and PPS in the stream (see Verified), so resuming at one should be self-contained.
- A newly connected receiver is sent packets starting at the next keyframe.

## Open

- Whether SPS/PPS are in the same AVPacket as the IDR slice (byte order is verified, packet boundaries are not). Check in the receiver test: the first NAL of every keyframe packet should be type 7.
- Queue size (number of packets) is not chosen.
- TCP head-of-line blocking and latency spikes: measure with real scrolling and animation.
- Capture is damage-driven: no frame arrives on a static screen; testsrc2 will not expose this. Handle before Phase 3 ends.
