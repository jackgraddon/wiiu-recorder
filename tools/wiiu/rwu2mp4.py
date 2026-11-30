#!/usr/bin/env python3
"""Convert a wiiu-recorder .rwu recording to MP4. Needs a C compiler (cc) and ffmpeg on PATH.

    python3 tools/wiiu/rwu2mp4.py recording.rwu [out.mp4] [--buttons]
    python3 tools/wiiu/rwu2mp4.py 0005000010106100-XXXXXXXX/ [--buttons]   # v0.3.0+ recording / Replay folder

--buttons draws the recorded GamePad buttons and sticks onto the TV video (recordings from v0.2.0 on).

Builds tools/wiiu/rwu2raw.c (with the upstream codec) into dist/rwu2raw on first use, decodes the recording to
raw RGB565 frames, and pipes them to ffmpeg (H.264, CRF 18). See rwu2raw.c for the .rwu layout.
"""
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
TOOL = REPO / "dist" / "rwu2raw"
SOURCES = [REPO / "tools" / "wiiu" / "rwu2raw.c", REPO / "codec" / "source" / "codec.c"]


def ensure_tool():
    if TOOL.exists() and all(TOOL.stat().st_mtime >= s.stat().st_mtime for s in SOURCES):
        return
    TOOL.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["cc", "-O2", "-I", str(REPO / "codec" / "include"), "-o", str(TOOL), *map(str, SOURCES)],
                   check=True)


def parts(src):
    """A .rwu file, or a v0.3.0+ folder of part-NNNN.rwu segments (in order)."""
    if src.is_dir():
        found = sorted(src.glob("part-*.rwu"))
        if not found:
            sys.exit(f"{src}: no part-*.rwu files")
        return found
    return [src]


def streams(src):
    """(stream id, output suffix) pairs present in the file; v1/v2 files hold the TV only."""
    head = parts(src)[0].read_bytes()[:32]
    version = int.from_bytes(head[4:8], "big")
    if version < 3:
        return [(0, "")]
    found = []
    if int.from_bytes(head[8:12], "big"):
        found.append((0, "-tv"))
    if int.from_bytes(head[24:28], "big"):
        found.append((1, "-gamepad"))
    return found


def main():
    args = [a for a in sys.argv[1:] if a != "--buttons"]
    buttons = "--buttons" in sys.argv
    src = Path(args[0])
    ensure_tool()
    rc = 0
    stem = src.name if src.is_dir() else src.stem
    for stream, suffix in streams(src):
        out = Path(args[1]) if len(args) > 1 and suffix == "" else src.parent / (stem + suffix + ".mp4")
        rc = convert(src, stream, out, buttons and stream == 0) or rc
    return rc


def convert(src, stream, out, buttons=False):
    cmd = [str(TOOL), "-s", str(stream)] + (["-b"] if buttons else []) + [str(p) for p in parts(src)]
    dec = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    w, h, fps = dec.stderr.readline().decode().split()
    ff = subprocess.Popen(
        ["ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb565le", "-s", f"{w}x{h}",
         "-r", fps, "-i", "-", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-crf", "18", str(out)],
        stdin=dec.stdout)
    dec.stdout.close()
    summary = dec.stderr.read().decode().strip()
    dec.wait()
    ff.wait()
    print(f"{src.name}: {w}x{h} @ {fps} fps; {summary}; wrote {out}")
    return dec.returncode or ff.returncode


if __name__ == "__main__":
    sys.exit(main())
