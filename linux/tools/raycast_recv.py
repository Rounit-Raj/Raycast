#!/usr/bin/env python3
"""raycast_recv: reference receiver / contract checker for the Raycast wire format.

Wire format (docs/streaming-design.md): 13-byte little-endian header
(u32 payload_length, i64 pts in microseconds, u8 flags; bit 0 = keyframe)
followed by payload_length bytes of H.264 Annex B.

Usage:
  raycast_recv.py selftest
  raycast_recv.py serve [port] [out.h264]    (listens on 127.0.0.1, one connection)
  raycast_recv.py connect [port] [out.h264] [delay_ms]  (connects to 127.0.0.1; the sender listens;
                                                       delay_ms sleeps after each packet to simulate a slow link)
"""
import re
import socket
import struct
import sys
import threading
import time

HEADER = struct.Struct("<IqB")  # 4 + 8 + 1 = 13 bytes, no padding with '<'
assert HEADER.size == 13
MAX_PAYLOAD = 4 * 1024 * 1024
NAL_RE = re.compile(rb"\x00\x00\x01(.)", re.S)


class ProtocolError(Exception):
    pass


def recv_exact(sock, n, what):
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ProtocolError(
                f"connection closed while reading {what} ({len(buf)} of {n} bytes)")
        buf += chunk
    return bytes(buf)


def read_packet(sock):
    """Returns (pts, flags, payload), or None on a clean close at a packet boundary."""
    head = sock.recv(HEADER.size)
    if not head:
        return None
    if len(head) < HEADER.size:
        head += recv_exact(sock, HEADER.size - len(head), "header")
    length, pts, flags = HEADER.unpack(head)
    if flags & 0xFE:
        raise ProtocolError(f"reserved flag bits set (flags=0x{flags:02x})")
    if length == 0:
        raise ProtocolError("payload_length is 0")
    if length > MAX_PAYLOAD:
        raise ProtocolError(f"payload_length {length} exceeds MAX_PAYLOAD {MAX_PAYLOAD}")
    payload = recv_exact(sock, length, "payload")
    return pts, flags, payload


def check_payload(payload, flags):
    if not (payload.startswith(b"\x00\x00\x01") or payload.startswith(b"\x00\x00\x00\x01")):
        raise ProtocolError("payload does not start with an Annex B start code")
    types = [m.group(1)[0] & 31 for m in NAL_RE.finditer(payload)]
    has_idr = 5 in types
    is_key = bool(flags & 1)
    if is_key != has_idr:
        raise ProtocolError(
            f"keyframe flag ({int(is_key)}) does not match IDR slice presence ({int(has_idr)})")
    if is_key and types[0] != 7:
        raise ProtocolError(f"keyframe packet starts with NAL type {types[0]}, not SPS (7)")


def serve_connection(sock, out=None, delay_s=0.0):
    st = dict(packets=0, keyframes=0, bytes=0, first_pts=None, last_pts=None, pts_backwards=0)
    while True:
        pkt = read_packet(sock)
        if pkt is None:
            return st
        pts, flags, payload = pkt
        check_payload(payload, flags)
        st["packets"] += 1
        st["bytes"] += len(payload)
        st["keyframes"] += flags & 1
        if st["first_pts"] is None:
            st["first_pts"] = pts
        elif pts < st["last_pts"]:
            st["pts_backwards"] += 1
        st["last_pts"] = pts
        if out:
            out.write(payload)
        if delay_s:
            time.sleep(delay_s)


def serve(port, out_path):
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(1)
    print(f"listening on 127.0.0.1:{port}", flush=True)
    conn, addr = srv.accept()
    print(f"connection from {addr}", flush=True)
    return receive(conn, out_path)


def connect(port, out_path, delay_s=0.0):
    conn = socket.create_connection(("127.0.0.1", port), timeout=10)
    conn.settimeout(None)
    print(f"connected to 127.0.0.1:{port}", flush=True)
    return receive(conn, out_path, delay_s)


def receive(conn, out_path, delay_s=0.0):
    out = open(out_path, "wb") if out_path else None
    t0 = time.monotonic()
    try:
        st = serve_connection(conn, out, delay_s)
    except ProtocolError as e:
        print(f"PROTOCOL ERROR: {e}")
        return 1
    finally:
        conn.close()
        if out:
            out.close()
    wall = time.monotonic() - t0
    print(f"packets {st['packets']}, keyframes {st['keyframes']}, payload bytes {st['bytes']}, "
          f"{wall:.2f} s")
    print(f"pts first {st['first_pts']} us, last {st['last_pts']} us, "
          f"went backwards {st['pts_backwards']} times")
    return 0


# ---- self-test ----
SC = b"\x00\x00\x00\x01"
SPS = SC + b"\x67" + b"\xaa" * 6
PPS = SC + b"\x68" + b"\xaa" * 3
IDR = SC + b"\x65" + b"\xaa" * 20
P = SC + b"\x41" + b"\xaa" * 20
KEY = SPS + PPS + IDR


def frame(pts, flags, payload, length=None):
    return HEADER.pack(len(payload) if length is None else length, pts, flags) + payload


def run_case(name, data, expect_err=None, expect_stats=None, slow=False):
    a, b = socket.socketpair()

    def send():
        try:
            if slow:
                for i in range(20):
                    a.sendall(data[i:i + 1])
                    time.sleep(0.001)
                a.sendall(data[20:])
            else:
                a.sendall(data)
        except OSError:
            pass
        finally:
            a.close()

    t = threading.Thread(target=send)
    t.start()
    st, err = None, None
    try:
        st = serve_connection(b)
    except ProtocolError as e:
        err = str(e)
    finally:
        b.close()
        t.join()
    if expect_err is None:
        ok = err is None and all(st[k] == v for k, v in expect_stats.items())
        detail = f"stats {st}" if err is None else f"unexpected error: {err}"
    else:
        ok = err is not None and expect_err in err
        detail = f"error: {err}" if err else f"no error, stats {st}"
    print(f"{'PASS' if ok else 'FAIL'}  {name:18s} {detail}")
    return ok


def selftest():
    at_limit = SC + b"\x41" + b"\xaa" * (MAX_PAYLOAD - len(SC) - 1)
    assert len(at_limit) == MAX_PAYLOAD
    results = [
        run_case("ok_slow", frame(0, 1, KEY) + frame(16667, 0, P) + frame(33333, 0, P),
                 expect_stats=dict(packets=3, keyframes=1), slow=True),
        run_case("at_limit", frame(0, 0, at_limit), expect_stats=dict(packets=1)),
        run_case("over_limit", frame(0, 1, KEY, length=MAX_PAYLOAD + 1), "exceeds MAX_PAYLOAD"),
        run_case("reserved_bit", frame(0, 0x03, KEY), "reserved flag bits"),
        run_case("zero_length", frame(0, 0, b""), "payload_length is 0"),
        run_case("truncated", frame(0, 1, KEY)[:-3], "connection closed while reading payload"),
        run_case("key_without_sps", frame(0, 1, IDR), "not SPS"),
        run_case("flag_mismatch", frame(0, 0, KEY), "does not match IDR"),
        run_case("no_start_code", frame(0, 0, b"\xaa" * 10), "start code"),
    ]
    print(f"{sum(results)}/{len(results)} passed")
    return 0 if all(results) else 1


if __name__ == "__main__":
    args = sys.argv[1:]
    if args[:1] == ["selftest"]:
        sys.exit(selftest())
    if args[:1] == ["serve"]:
        port = int(args[1]) if len(args) > 1 else 5600
        out = args[2] if len(args) > 2 else None
        sys.exit(serve(port, out))
    if args[:1] == ["connect"]:
        port = int(args[1]) if len(args) > 1 else 5600
        out = args[2] if len(args) > 2 else None
        delay_ms = float(args[3]) if len(args) > 3 else 0.0
        sys.exit(connect(port, out, delay_ms / 1000.0))
    print(__doc__)
    sys.exit(2)
