#!/usr/bin/env python3
"""Convert a wiiu-recorder .rwu recording to MP4. Needs a C compiler (cc) and ffmpeg on PATH.

    python3 tools/wiiu/rwu2mp4.py recording.rwu [out.mp4] [--buttons]
    python3 tools/wiiu/rwu2mp4.py 0005000010106100-XXXXXXXX/ [--buttons]   # v0.3.0+ recording / Replay folder

--buttons draws the recorded GamePad buttons and sticks onto the TV video (recordings from v0.2.0 on).
--markers[=SECONDS] also cuts a clip around each marker added while recording (v0.3.6+): the SECONDS before the
marker (default 30) plus 2 s after, as <name>-tv-mark1.mp4, ... Marker times are always printed.

Builds tools/wiiu/rwu2raw.c (with the upstream codec) into dist/rwu2raw on first use, decodes the recording to
raw RGB565 frames, and pipes them to ffmpeg (H.264, CRF 18). See rwu2raw.c for the .rwu layout.
"""
import subprocess
import sys
import tempfile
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
    args = [a for a in sys.argv[1:] if a != "--buttons" and not a.startswith("--markers")]
    buttons = "--buttons" in sys.argv
    cut = next((a for a in sys.argv if a.startswith("--markers")), None)
    cut_s = float(cut.split("=", 1)[1]) if cut and "=" in cut else (30.0 if cut else 0.0)
    src = Path(args[0])
    ensure_tool()
    rc = 0
    stem = src.name if src.is_dir() else src.stem
    for stream, suffix in streams(src):
        out = Path(args[1]) if len(args) > 1 and suffix == "" else src.parent / (stem + suffix + ".mp4")
        marks = []
        rc = convert(src, stream, out, buttons and stream == 0, marks) or rc
        if marks and stream == 0 or (marks and suffix == "-gamepad"):
            print(f"  markers at: {', '.join(f'{m:.1f} s' for m in marks)}")
        for i, t in enumerate(marks if cut_s else [], 1):
            clip = out.with_name(f"{out.stem}-mark{i}.mp4")
            start = max(0.0, t - cut_s)
            subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-ss", f"{start:.2f}", "-i", str(out),
                            "-t", f"{t + 2 - start:.2f}", "-c:v", "libx264", "-crf", "18", "-pix_fmt", "yuv420p",
                            str(clip)], check=True)
            print(f"  wrote {clip}")
    return rc


def read_info(src):
    """The Viewer app's info.txt in a recording folder (title, tags, game, ...), as a dict; {} if there is none."""
    info = {}
    path = src / "info.txt" if src.is_dir() else None
    if path and path.exists():
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            if "=" in line and not line.startswith("#"):
                k, v = line.split("=", 1)
                info[k.strip()] = v.strip()
    return info


def metadata_args(src):
    """ffmpeg -metadata options from info.txt: title (or the game), the game as artist, tags as comment/keywords."""
    info = read_info(src)
    args = []
    title = info.get("title") or info.get("game")
    if title:
        args += ["-metadata", f"title={title}"]
    if info.get("game"):
        args += ["-metadata", f"artist={info['game']}", "-metadata", f"album={info['game']}"]
    if info.get("tags"):
        args += ["-metadata", f"comment=Tags: {info['tags']}", "-metadata", f"keywords={info['tags']}"]
    return args


def extract_audio(src, stream):
    """Write the recording's audio (v0.4.2+) aligned to `stream` into a temp s16be file: (path or None, rate)."""
    tmp = tempfile.NamedTemporaryFile(suffix=".pcm", delete=False)
    with tmp:
        res = subprocess.run([str(TOOL), "-a", "-s", str(stream)] + [str(p) for p in parts(src)], stdout=tmp,
                             stderr=subprocess.PIPE)
    if res.returncode != 0 or Path(tmp.name).stat().st_size == 0:
        Path(tmp.name).unlink()
        return None, 48000
    rate = next((int(l.split()[1]) for l in res.stderr.decode().splitlines() if l.startswith("AUDIO_RATE ")), 48000)
    return Path(tmp.name), rate


def convert(src, stream, out, buttons=False, marks=None):
    pcm, rate = extract_audio(src, stream)
    cmd = [str(TOOL), "-s", str(stream)] + (["-b"] if buttons else []) + [str(p) for p in parts(src)]
    dec = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    w, h, fps = dec.stderr.readline().decode().split()
    ff = subprocess.Popen(
        ["ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb565le", "-s", f"{w}x{h}",
         "-r", fps, "-i", "-"]
        + (["-f", "s16be", "-ar", str(rate), "-ac", "2", "-i", str(pcm), "-c:a", "aac", "-b:a", "192k"] if pcm else [])
        + ["-c:v", "libx264", "-pix_fmt", "yuv420p", "-crf", "18"] + metadata_args(src)
        + ["-movflags", "+use_metadata_tags", str(out)],
        stdin=dec.stdout)
    dec.stdout.close()
    lines = dec.stderr.read().decode().strip().splitlines()
    if marks is not None:
        marks.extend(float(l.split()[1]) for l in lines if l.startswith("MARK "))
    summary = "; ".join(l for l in lines if not l.startswith("MARK "))
    dec.wait()
    ff.wait()
    if pcm:
        pcm.unlink()
    print(f"{src.name}: {w}x{h} @ {fps} fps; {summary}; audio={'yes' if pcm else 'no'}; wrote {out}")
    return dec.returncode or ff.returncode


if __name__ == "__main__":
    sys.exit(main())
