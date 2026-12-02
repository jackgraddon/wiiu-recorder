# Linux build of the Replaii Converter app (x86_64 or arm64, whatever the build platform is):
#
#     docker buildx build --file tools/wiiu/converter/Dockerfile --output type=local,dest=out .
#
# writes out/replaii-converter-linux-<arch>.tar.gz. Ubuntu 22.04, so it runs on glibc 2.35 and newer.
FROM ubuntu:22.04 AS build
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends build-essential nasm curl git xz-utils \
      ca-certificates pkg-config python3 python3-venv python3-tk libpython3.10 binutils && rm -rf /var/lib/apt/lists/*
WORKDIR /src
# ffmpeg first, so changing the app does not rebuild it.
COPY tools/wiiu/converter/build-ffmpeg.sh tools/wiiu/converter/
RUN WORK=/ffbuild tools/wiiu/converter/build-ffmpeg.sh /ffmpeg
COPY codec codec
COPY tools/wiiu tools/wiiu
RUN FFMPEG_BIN=/ffmpeg/ffmpeg tools/wiiu/converter/build.sh

FROM scratch
COPY --from=build /src/dist/converter/replaii-converter-linux-*.tar.gz /
