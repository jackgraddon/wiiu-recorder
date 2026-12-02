# Building wiiu-recorder

## Host tests (no Wii U toolchain)

The portable recording state machine is plain C11 and is tested with the host compiler:

```sh
make test          # -> wiiu/tests/test_recorder_state
```

## Wii U plugin skeleton

The plugin is a WUPS plugin for the Aroma environment. It builds to `wiiu-recorder.wps`.

Required toolchain:

- devkitPPC (PowerPC GCC for Wii U) and `DEVKITPRO` / `DEVKITPPC` exported;
- [wut](https://github.com/devkitPro/wut);
- [WiiUPluginSystem (libwups)](https://github.com/wiiu-env/WiiUPluginSystem) installed under `$DEVKITPRO/wups`;
- an Aroma environment with the WUPS backend installed on the console.

```sh
make wiiu-plugin                 # wiiu/plugin/wiiu-recorder.wps
make wiiu-plugin CAPTURE_HOOK=1  # also registers the frame-counting GX2SwapScanBuffers probe
make clean
```

Copy the resulting `.wps` to `sd:/wiiu/environments/<environment>/plugins/` and reboot into Aroma. The plugin
has no on-screen UI yet; it only maintains lifecycle state. Enabling `CAPTURE_HOOK=1` counts swap calls but
does not copy or save pixels. See [`wiiu-capture-plan.md`](wiiu-capture-plan.md) before extending the hook.

The build pattern follows the public `example_plugin` Makefile from the WiiUPluginSystem project (LGPL-3.0);
no WUPS source, headers or binaries are vendored here. They are linked from the installed SDK. The 3DS build instructions for the preserved upstream tree remain in
[`building.md`](building.md) (upstream 3DS documentation).

## Docker build (no local toolchain)

`tools/wiiu/Dockerfile` uses the pinned `wiiu-env/devkitppc` and `wiiupluginsystem` images, so a build only needs
Docker with BuildKit:

```sh
docker buildx build -f tools/wiiu/Dockerfile --output type=local,dest=dist .
# dist/wiiu-recorder.wps
docker buildx build -f tools/wiiu/Dockerfile --build-arg CAPTURE_HOOK=1 \
  --output type=local,dest=dist-probe .
# dist-probe/wiiu-recorder.wps (frame-counting probe)
```

Releases: the **Wii U release** workflow (`.github/workflows/wiiu-release.yml`, built by
`tools/wiiu/Dockerfile.release`) builds the plugin and the viewer and attaches `wiiu-recorder-sd.zip` to each
published release; it can also be run by hand from the Actions tab. The zip is laid out like the SD card: extract
it to the card's root. Reported hardware results go in
[`wiiu-hardware-testing.md`](wiiu-hardware-testing.md).

## Upstream 3DS build

The original `app/`, `plugin/` and `sysmod/` targets still build with devkitARM, but they are **reference code
for this fork** and produce the original 3DS artifacts (`3ds-recorder.cia`, `rec3ds.cxi`, `rec3ds-launch.3gx`).
See [`building.md`](building.md) for those commands.

## Local build on macOS (preferred over CI)

Install devkitPro's pacman package, then `sudo dkp-pacman -S wiiu-dev`. WUPS, libfunctionpatcher and wums are
not in that repo: clone `wiiu-env/WiiUModuleSystem`, `wiiu-env/libfunctionpatcher` and
`wiiu-env/WiiUPluginSystem` and run `sudo make install` in each (in that order) with `DEVKITPRO=/opt/devkitpro`
and `DEVKITPPC` set. Then `make wiiu-plugin CAPTURE_HOOK=1` and copy the `.wps` to the SD card.

The plugin also links `libnotifications` (wiiu-env, LGPL-3.0, for on-screen messages). Install it like the others
(`git clone https://github.com/wiiu-env/libnotifications && sudo make install`), or point the build at an
uninstalled copy: `make -C wiiu/plugin EXTRA_LIBDIRS=/path/to/libnotifications`.
