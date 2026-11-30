#!/usr/bin/env python3
"""Convert a wiiu-recorder .rwu recording to MP4 (needs ffmpeg on PATH). No third-party Python packages.

    python3 tools/wiiu/rwu2mp4.py recording.rwu [out.mp4]

.rwu v1 (integers big-endian; see wiiu/plugin/source/main.c):
  header 32 B: "RWU1", version, width, height, pixel format (8 = RGB565), source fps x1000, capture interval
  frame:  "FRAM", seq, source frame number, flags (bit 0 keyframe), payload size, 12 reserved bytes, payload
          payload = XOR-RLE stream (upstream 3DS codec, little-endian u16 tokens/words) against the previous frame
  end:    "END!", frames written, frames dropped, 0, 0   (missing if the game exited mid-recording)

Frames are placed by their source frame number, so dropped capture slots repeat the previous frame and the
video keeps real-time speed.
"""
import struct
import subprocess
import sys
from pathlib import Path


def apply_xrle(prev: bytes, payload: bytes, n_words: int, keyframe: bool) -> bytes:
    """Return the new frame as big-endian RGB565 bytes."""
    xor = bytearray(n_words * 2)
    pos = i = 0
    end = len(payload)
    while pos + 2 <= end:
        t = payload[pos] | (payload[pos + 1] << 8)
        pos += 2
        count = (t & 0x7FFF) + 1
        if i + count > n_words:
            raise ValueError("token overruns frame")
        if t & 0x8000:
            lit = bytearray(payload[pos:pos + count * 2])
            lit[0::2], lit[1::2] = lit[1::2], lit[0::2]  # little-endian words -> big-endian bytes
            xor[i * 2:(i + count) * 2] = lit
            pos += count * 2
        i += count
    if keyframe:
        return bytes(xor)
    return (int.from_bytes(prev, "big") ^ int.from_bytes(xor, "big")).to_bytes(n_words * 2, "big")


def main():
    src = Path(sys.argv[1])
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else src.with_suffix(".mp4")
    data = src.read_bytes()
    magic, version, w, h, fmt, fps_milli, interval = struct.unpack(">4s6I", data[:28])
    if magic != b"RWU1" or version != 1 or fmt != 8:
        sys.exit(f"{src}: unsupported file ({magic!r} v{version} fmt {fmt})")
    fps = fps_milli / 1000 / interval
    n_words = w * h
    print(f"{src.name}: {w}x{h} RGB565, {fps:g} fps target", flush=True)

    ff = subprocess.Popen(
        ["ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb565be", "-s", f"{w}x{h}",
         "-r", f"{fps:g}", "-i", "-", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-crf", "18", str(out)],
        stdin=subprocess.PIPE)

    pos, frame, first_src, slots_out, decoded, keyframes, footer = 32, None, None, 0, 0, 0, None
    while pos + 4 <= len(data):
        tag = data[pos:pos + 4]
        if tag == b"END!":
            footer = struct.unpack(">II", data[pos + 4:pos + 12])
            break
        if tag != b"FRAM" or pos + 32 > len(data):
            print(f"stopping at offset {pos}: {'truncated' if tag == b'FRAM' else 'unexpected ' + repr(tag)}")
            break
        seq, src_n, flags, size = struct.unpack(">IIII", data[pos + 4:pos + 20])
        payload = data[pos + 32:pos + 32 + size]
        if len(payload) < size:
            print(f"frame {seq} truncated")
            break
        pos += 32 + size
        key = bool(flags & 1)
        if frame is None and not key:
            continue  # cannot start on a delta
        frame = apply_xrle(frame, payload, n_words, key)
        decoded += 1
        keyframes += key
        if first_src is None:
            first_src = src_n
        slot = (src_n - first_src) // interval
        while slots_out <= slot:  # repeat the frame across dropped slots to keep real time
            ff.stdin.write(frame)
            slots_out += 1

    ff.stdin.close()
    ff.wait()
    print(f"decoded {decoded} frames ({keyframes} keyframes) into {slots_out} video frames "
          f"({slots_out / fps:.1f} s); footer={footer}; wrote {out}", flush=True)


if __name__ == "__main__":
    main()
