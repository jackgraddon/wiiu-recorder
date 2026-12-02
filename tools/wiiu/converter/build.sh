#!/usr/bin/env bash
# Build the Riiplay Converter app for this machine (macOS, Linux, or Windows under MSYS2) into dist/converter/:
#   macOS: riiplay-converter-macos-<arch>.zip   (Riiplay Converter.app)
#   Linux: riiplay-converter-linux-<arch>.tar.gz (riiplay-converter/ folder; run ./riiplay-converter)
#   Windows: riiplay-converter-windows-x64.zip   (riiplay-converter\riiplay-converter.exe); run from an MSYS2 UCRT64
#            shell with mingw-w64 gcc, make, nasm, git, curl and a Windows Python (with Tk) as PYTHON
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
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) OS=windows; EXE=.exe; VBIN=Scripts ;; Darwin) OS=macos; EXE=; VBIN=bin ;;
  *) OS=linux; EXE=; VBIN=bin ;; esac
mkdir -p "$BIN"

"${CC:-cc}" -O2 -I "$REPO/codec/include" -o "$BIN/rwu2raw$EXE" $([ $OS = windows ] && echo -static) "$REPO/tools/wiiu/rwu2raw.c" "$REPO/codec/source/codec.c"
if [ -n "${FFMPEG_BIN:-}" ]; then
  cp "$FFMPEG_BIN" "$BIN/ffmpeg$EXE"
elif [ ! -x "$BIN/ffmpeg$EXE" ]; then
  WORK="$OUT/ffmpeg-build" "$HERE/build-ffmpeg.sh" "$BIN"
fi

"$PYTHON" -c "import tkinter" || { echo "this python has no Tk (macOS: brew install python-tk; Linux: python3-tk)"; exit 1; }
[ -x "$OUT/venv/$VBIN/pyinstaller$EXE" ] || { "$PYTHON" -m venv "$OUT/venv" && "$OUT/venv/$VBIN/python$EXE" -m pip install -q pyinstaller; }
[ $OS = windows ] && BIN_ARG=$(cygpath -w "$BIN") || BIN_ARG=$BIN
BIN_DIR="$BIN_ARG" APP_VERSION="$VERSION" "$OUT/venv/$VBIN/pyinstaller$EXE" --noconfirm --clean \
  --distpath "$OUT/app" --workpath "$OUT/work" "$HERE/riiplay-converter.spec"

cd "$OUT/app"
if [ $OS = windows ]; then
  riiplay-converter/riiplay-converter.exe --self-test
  PKG="$OUT/riiplay-converter-windows-$ARCH.zip"
  rm -f "$PKG" && powershell -NoProfile -Command "Compress-Archive -Path riiplay-converter -DestinationPath '$(cygpath -w "$PKG")'"
elif [ $OS = macos ]; then
  "Riiplay Converter.app/Contents/MacOS/riiplay-converter" --self-test
  PKG="$OUT/riiplay-converter-macos-$ARCH.zip"
  rm -f "$PKG" && ditto -c -k --keepParent "Riiplay Converter.app" "$PKG"
else
  riiplay-converter/riiplay-converter --self-test
  PKG="$OUT/riiplay-converter-linux-$ARCH.tar.gz"
  tar czf "$PKG" riiplay-converter
fi
echo "wrote $PKG ($(du -h "$PKG" | cut -f1))"
