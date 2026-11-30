#!/usr/bin/env python3
"""Receive raw frames sent by the wiiu-recorder probe (v0.0.19+) and save them as PNG.

Protocol per TCP connection: b"WRF1", then width, height, pitch, GX2 surface format, payload byte count
(big-endian u32 each), then the raw linear surface. Only R10G10B10A2_UNORM (format 0x19) is decoded.

    python3 tools/wiiu/frame_receiver.py dist/frames            # listen for frames
    python3 tools/wiiu/frame_receiver.py frame-1.wrf [...]      # decode files saved to SD (v0.0.22+)
"""
import socket
import struct
import sys
import time
import zlib
from pathlib import Path

PORT = 4406
FMT_R10G10B10A2 = 0x19
FMT_RGB565 = 0x8  # little-endian u16, written by the v0.0.26+ downscaler


def recv_exact(conn, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = conn.recv(min(1 << 20, n - len(buf)))
        if not chunk:
            raise EOFError(f"connection closed after {len(buf)}/{n} bytes")
        buf += chunk
    return bytes(buf)


def to_rgb8(raw, width, height, pitch):
    """GPU surfaces are little-endian: R bits 0-9, G 10-19, B 20-29, A 30-31."""
    rows = []
    words = struct.unpack(f"<{pitch * height}I", raw[: pitch * height * 4])
    for y in range(height):
        row = bytearray(1 + width * 3)  # leading PNG filter byte 0
        base = y * pitch
        o = 1
        for x in range(width):
            v = words[base + x]
            row[o] = (v & 0x3FF) >> 2
            row[o + 1] = ((v >> 10) & 0x3FF) >> 2
            row[o + 2] = ((v >> 20) & 0x3FF) >> 2
            o += 3
        rows.append(bytes(row))
    return b"".join(rows)


def rgb565_to_rgb8(raw, width, height, pitch):
    words = struct.unpack(f"<{pitch * height}H", raw[: pitch * height * 2])
    rows = []
    for y in range(height):
        row = bytearray(1 + width * 3)
        o = 1
        for v in words[y * pitch:y * pitch + width]:
            r, g, b = v >> 11, (v >> 5) & 0x3F, v & 0x1F
            row[o] = (r << 3) | (r >> 2)
            row[o + 1] = (g << 2) | (g >> 4)
            row[o + 2] = (b << 3) | (b >> 2)
            o += 3
        rows.append(bytes(row))
    return b"".join(rows)


def write_png(path, width, height, rgb_rows):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(rgb_rows, 6)) + chunk(b"IEND", b"")
    path.write_bytes(png)


def decode_file(path):
    data = Path(path).read_bytes()
    magic, w, h, pitch, fmt, size = struct.unpack(">4sIIIII", data[:24])
    if magic != b"WRF1" or fmt not in (FMT_R10G10B10A2, FMT_RGB565) or len(data) < 24 + size:
        print(f"{path}: not a complete WRF1 frame (fmt 0x{fmt:X})", flush=True)
        return
    out = Path(path).with_suffix(".png")
    decode = to_rgb8 if fmt == FMT_R10G10B10A2 else rgb565_to_rgb8
    write_png(out, w, h, decode(data[24:24 + size], w, h, pitch))
    print(f"{path}: {w}x{h} -> {out}", flush=True)


def main():
    if len(sys.argv) > 1 and sys.argv[1].endswith(".wrf"):
        for path in sys.argv[1:]:
            decode_file(path)
        return
    out = Path(sys.argv[1] if len(sys.argv) > 1 else "frames")
    out.mkdir(parents=True, exist_ok=True)
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", PORT))
    srv.listen(4)
    print(f"listening on tcp/{PORT}, saving to {out}", flush=True)
    while True:
        conn, addr = srv.accept()
        with conn:
            try:
                t0 = time.time()
                magic, w, h, pitch, fmt, size = struct.unpack(">4sIIIII", recv_exact(conn, 24))
                if magic != b"WRF1":
                    print(f"{addr[0]}: bad magic {magic!r}", flush=True)
                    continue
                raw = recv_exact(conn, size)
                stamp = time.strftime("%Y%m%d-%H%M%S")
                base = out / f"frame-{stamp}-{w}x{h}"
                base.with_suffix(".raw").write_bytes(raw)
                print(f"{addr[0]}: {w}x{h} pitch={pitch} fmt=0x{fmt:X} {size} bytes in {time.time() - t0:.2f}s",
                      flush=True)
                if fmt == FMT_R10G10B10A2:
                    write_png(base.with_suffix(".png"), w, h, to_rgb8(raw, w, h, pitch))
                    print(f"  saved {base.with_suffix('.png')}", flush=True)
            except Exception as exc:  # keep listening for the next frame
                print(f"{addr[0]}: {exc}", flush=True)


if __name__ == "__main__":
    main()
