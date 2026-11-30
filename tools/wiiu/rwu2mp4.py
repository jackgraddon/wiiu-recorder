#!/usr/bin/env python3
"""Convert a wiiu-recorder .rwu recording to MP4. Needs a C compiler (cc) and ffmpeg on PATH.

    python3 tools/wiiu/rwu2mp4.py recording.rwu [out.mp4]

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


def main():
    src = Path(sys.argv[1])
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else src.with_suffix(".mp4")
    ensure_tool()
    dec = subprocess.Popen([str(TOOL), str(src)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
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
