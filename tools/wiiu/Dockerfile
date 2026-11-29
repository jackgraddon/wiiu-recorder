# Build the wiiu-recorder WUPS plugin without installing devkitPPC locally.
#    docker buildx build -f tools/wiiu/Dockerfile --output type=local,dest=dist .
#    # dist/wiiu-recorder.wps
FROM ghcr.io/wiiu-env/devkitppc:20260225 AS build

ARG CAPTURE_HOOK=0
COPY --from=ghcr.io/wiiu-env/wiiupluginsystem:20260418 /artifacts/wups $DEVKITPRO/wups
COPY --from=ghcr.io/wiiu-env/libfunctionpatcher:20260331 /artifacts $DEVKITPRO

WORKDIR /src
COPY . .
RUN make -C wiiu/plugin CAPTURE_HOOK=${CAPTURE_HOOK}

FROM scratch
COPY --from=build /src/wiiu/plugin/wiiu-recorder.wps /wiiu-recorder.wps
