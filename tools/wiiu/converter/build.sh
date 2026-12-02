#!/usr/bin/env bash
# Build the Riiplay Converter app for this machine (macOS or Linux) into dist/converter/:
#   macOS: riiplay-converter-macos-<arch>.zip   (Riiplay Converter.app)
#   Linux: riiplay-converter-linux-<arch>.tar.gz (riiplay-converter/ folder; run ./riiplay-converter)
#
#     tools/wiiu/converter/build.sh            # needs python3 with Tk, cc, make, nasm, curl, git
#
# FFMPEG_BIN=/path/to/ffmpeg skips building ffmpeg (any ffmpeg with libx264 + aac works; build-ffmpeg.sh makes a
# small static one). PYTHON picks the interpreter (default python3); a venv with PyInstaller is made under the
# output folder.
set -euo pipefail

REPO=$(cd "$(dirname "$0")/../../.." && pwd)
HERE="$REPO/tools/wiiu/converter"
OUT="$REPO/dist/converter"
BIN="$OUT/bin"
PYTHON=${PYTHON:-python3}
VERSION=$(sed -n 's/^VERSION = "\(.*\)"/\1/p' "$HERE/riiplay_converter.py")
ARCH=$(uname -m); [ "$ARCH" = aarch64 ] && ARCH=arm64; [ "$ARCH" = x86_64 ] && ARCH=x64
mkdir -p "$BIN"

cc -O2 -I "$REPO/codec/include" -o "$BIN/rwu2raw" "$REPO/tools/wiiu/rwu2raw.c" "$REPO/codec/source/codec.c"
if [ -n "${FFMPEG_BIN:-}" ]; then
  cp "$FFMPEG_BIN" "$BIN/ffmpeg"
elif [ ! -x "$BIN/ffmpeg" ]; then
  WORK="$OUT/ffmpeg-build" "$HERE/build-ffmpeg.sh" "$BIN"
fi

"$PYTHON" -c "import tkinter" || { echo "this python has no Tk (macOS: brew install python-tk; Linux: python3-tk)"; exit 1; }
[ -x "$OUT/venv/bin/pyinstaller" ] || { "$PYTHON" -m venv "$OUT/venv" && "$OUT/venv/bin/pip" install -q pyinstaller; }
BIN_DIR="$BIN" APP_VERSION="$VERSION" "$OUT/venv/bin/pyinstaller" --noconfirm --clean \
  --distpath "$OUT/app" --workpath "$OUT/work" "$HERE/riiplay-converter.spec"

cd "$OUT/app"
if [ "$(uname)" = Darwin ]; then
  "Riiplay Converter.app/Contents/MacOS/riiplay-converter" --self-test
  PKG="$OUT/riiplay-converter-macos-$ARCH.zip"
  rm -f "$PKG" && ditto -c -k --keepParent "Riiplay Converter.app" "$PKG"
else
  riiplay-converter/riiplay-converter --self-test
  PKG="$OUT/riiplay-converter-linux-$ARCH.tar.gz"
  tar czf "$PKG" riiplay-converter
fi
echo "wrote $PKG ($(du -h "$PKG" | cut -f1))"
