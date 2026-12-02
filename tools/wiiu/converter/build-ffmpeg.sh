#!/usr/bin/env bash
# Build a small, self-contained ffmpeg for the Riiplay Converter app: x264 and ffmpeg from source, statically linked
# (only the system C library is linked dynamically), with just what rwu2mp4.py uses: raw RGB565 video and s16be PCM in,
# H.264 (libx264) + AAC out to MP4, and MP4 back in for the marker clips. About 6 MB instead of ~80 MB.
#
#     tools/wiiu/converter/build-ffmpeg.sh OUT_DIR      # writes OUT_DIR/ffmpeg (.exe on MSYS2); needs cc, make, nasm, curl, git
#
# The result is GPL (libx264), like the static ffmpeg builds people download; the sources are the versions below.
set -euo pipefail

FFMPEG_VERSION=8.0.1
X264_BRANCH=stable

OUT=$(mkdir -p "$1" && cd "$1" && pwd)
WORK=${WORK:-$(mktemp -d)}
PREFIX="$WORK/prefix"
case "$(uname -s)" in MINGW*|MSYS*) EXE=.exe; STATIC=-static ;; *) EXE=; STATIC= ;; esac
JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
mkdir -p "$PREFIX"
cd "$WORK"

if [ ! -f "$PREFIX/lib/libx264.a" ]; then
  [ -d x264 ] || git clone --quiet --depth 1 --branch "$X264_BRANCH" https://code.videolan.org/videolan/x264.git x264
  (cd x264 && echo "x264 $(git rev-parse HEAD)" &&
    ./configure --prefix="$PREFIX" --enable-static --enable-pic --disable-cli --disable-opencl --disable-lavf \
      --disable-swscale --disable-ffms --disable-gpac --disable-lsmash &&
    make -j"$JOBS" && make install)
fi

[ -d "ffmpeg-$FFMPEG_VERSION" ] || curl -fsSL "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz" | tar xJ
cd "ffmpeg-$FFMPEG_VERSION"
PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig" ./configure --prefix="$PREFIX" \
  --pkg-config-flags=--static --extra-cflags="-I$PREFIX/include" --extra-ldflags="-L$PREFIX/lib $STATIC" \
  --enable-gpl --enable-libx264 --enable-static --disable-shared \
  --disable-autodetect --disable-doc --disable-debug --disable-network --disable-ffplay --disable-ffprobe \
  --disable-everything \
  --enable-protocol=file,pipe,fd \
  --enable-demuxer=rawvideo,pcm_s16be,mov \
  --enable-muxer=mp4,mov \
  --enable-decoder=rawvideo,pcm_s16be,h264,aac \
  --enable-encoder=libx264,aac \
  --enable-parser=h264,aac \
  --enable-bsf=aac_adtstoasc,h264_mp4toannexb \
  --enable-filter=buffer,buffersink,abuffer,abuffersink,scale,format,aformat,aresample,null,anull,trim,atrim,setpts,asetpts,copy,acopy
make -j"$JOBS"
cp "ffmpeg$EXE" "$OUT/ffmpeg$EXE"
strip "$OUT/ffmpeg$EXE" 2>/dev/null || true
"$OUT/ffmpeg$EXE" -hide_banner -version | head -1
