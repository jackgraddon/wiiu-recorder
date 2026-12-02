<p align="center"><img src="wiiu/viewer/assets/brand/splash-tv.png" alt="Riiplay" width="640"></p>

# Riiplay

A gameplay recorder for the Wii U, in two parts:

- **Capture Plugin**, an [Aroma](https://aroma.foryour.cafe/) plugin that records the TV and GamePad screens with
  sound while you play and saves the recordings to the SD card. A Replay buffer lets you save the last 15 s to
  2 min after something happens.
- **Riiplay**, a Wii U Menu app for your clip library: browse, play, title, tag and favorite your recordings, in
  the style of the Wii U's own system apps.

It also includes a desktop tool that converts recordings to MP4 for sharing!

It started as a fork of [3DS Recorder](https://github.com/BolgarMaxym97/3ds-recorder) and keeps that project's
model: capture cheaply on the console, store compressed frames on the SD card, convert on a computer.

## What it does

- **Both screens, with audio**: the TV and GamePad pictures as separate videos, each with its own sound (the
  GamePad speaker is recorded separately; in the HOME Menu its sound is mixed into the TV audio).
- **In games and the HOME Menu**: a recording carries on through the HOME Menu.
- **Replay**: always records the last N seconds; a button combo saves it as a clip. Markers flag moments in a
  longer recording.
- **Low impact**: the GPU shrinks each frame before the CPU touches it, and compression runs on two cores. In
  Mario Kart 8 at 200cc the game stays at ~58-59 fps while recording, with ~1% of TV frames skipped.
- **Settings in the Aroma menu** (L + D-pad Down + Minus): combos, frame rate (10/15/20 fps), resolution
  (Standard 640x360 or High 960x540 TV), quality (Fast, Smaller, Lossless), screens, Replay length and more.
- **Riiplay**: a library on the GamePad (All Recordings, Clips, Favorites; sort and filter by game or tag) with
  the selected recording's details on the TV; title, tag, favorite or delete recordings; play the TV video on the
  TV and the GamePad video on the GamePad, with a draggable playhead and marker jumps. Touch or buttons
  throughout, light and dark themes.
- **TVii button** (experimental): the plugin can put the Nintendo TVii icon back on the Wii U Menu and open
  Riiplay from it, patched in memory only (nothing is written to system storage).
- **MP4 conversion** on a computer, with the recording's title, game and tags in the MP4's metadata, optional
  button overlay and marker clips.

Recordings are folders of 5-second `.rwu` parts in `sd:/wiiu-recorder/` (format: see
[`tools/wiiu/rwu2raw.c`](tools/wiiu/rwu2raw.c)).

## Install

1. Extract `wiiu-recorder-sd.zip` to the root of the SD card. It holds both parts, laid out like the card:
   `wiiu/environments/aroma/plugins/wiiu-recorder.wps` (Capture Plugin) and `wiiu/apps/wiiu-recorder-viewer.wuhb`
   (Riiplay). Or copy the two files there yourself.
2. Reboot the console. Riiplay appears on the Wii U Menu.
3. In a game, press **R + right stick click** to start/stop recording (**L + right stick click** saves a Replay
   clip when Replay is on). Wii Remotes: hold **1 + 2 + Down** to record, **1 + 2** to save a clip.

See [`docs/wiiu-usage.md`](docs/wiiu-usage.md) for every setting, Riiplay's controls and converting to MP4.

## Convert to MP4

**Riiplay Converter** (Windows, macOS and Linux): download `riiplay-converter-windows-x64.zip`,
`riiplay-converter-macos-arm64.zip` (Intel: `-macos-x64`) or `riiplay-converter-linux-<arch>.tar.gz` from the [latest release](https://github.com/jackgraddon/wiiu-recorder/releases/latest).
Nothing else to install (ffmpeg is inside). Open a recording folder or the SD card's `wiiu-recorder` folder (or drop
it on the app's icon on a Mac), tick the recordings, choose TV/GamePad, the button overlay and marker clips, and press
**Convert**. Details in [`docs/wiiu-usage.md`](docs/wiiu-usage.md#riiplay-converter-desktop-app).

From a checkout (needs a C compiler and ffmpeg), copy the recording folder from the SD card, then:

```sh
python3 tools/wiiu/rwu2mp4.py path/to/000500001010EC00-32A0A27D/              # -> ...-tv.mp4, ...-gamepad.mp4
python3 tools/wiiu/rwu2mp4.py path/to/recording/ --buttons --markers=20       # button overlay, clips at markers
```

## Build

Requires devkitPro (devkitPPC, wut, WUPS, libfunctionpatcher, libnotifications; SDL2 for Riiplay).

```sh
make test                                   # host tests, no Wii U toolchain needed
make -C wiiu/plugin CAPTURE_HOOK=1          # Capture Plugin: wiiu/plugin/wiiu-recorder.wps
make -C wiiu/viewer                         # Riiplay: wiiu/viewer/wiiu-recorder-viewer.wuhb
make -C wiiu/viewer/desktop run             # Riiplay on a Mac/PC (keyboard = GamePad), for UI work
make -C wiiu/viewer/desktop icons brand     # redraw the column icons, app icon and splash from their SVGs
tools/wiiu/converter/build.sh               # Riiplay Converter for this Mac/Linux PC: dist/converter/*.zip|tar.gz
docker buildx build -f tools/wiiu/converter/Dockerfile -o out .   # Riiplay Converter for Linux, from any machine
```

[`docs/wiiu-building.md`](docs/wiiu-building.md) covers the toolchain and installing over FTP.

## Layout

| Path | Role |
|---|---|
| [`wiiu/plugin/`](wiiu/plugin/) | Capture Plugin (capture, GPU downscale, encoders, writer, audio, Replay, settings, TVii button) |
| [`wiiu/viewer/`](wiiu/viewer/) | Riiplay (SDL2); `assets/` holds its icon and brand SVGs, `desktop/` builds it for a computer |
| [`wiiu/tests/`](wiiu/tests/) | Host tests for the recorder state machine |
| [`codec/`](codec/) | Frame codecs shared by the plugin, the Viewer and the tools (q565 lossless, c420 4:2:0) |
| [`tools/wiiu/`](tools/wiiu/) | `rwu2raw` decoder, `rwu2mp4.py` converter, log and frame receivers; `converter/` is the Riiplay Converter desktop app |
| [`docs/`](docs/) | [Usage](docs/wiiu-usage.md), [building](docs/wiiu-building.md), [hardware test log](docs/wiiu-hardware-testing.md), [roadmap](docs/wiiu-roadmap.md), [Riiplay design](docs/wiiu-viewer-app-design.md), [Riiplay console checks](docs/wiiu-viewer-test-notes.md) |
| `app/`, `plugin/`, `sysmod/`, `spike/`, `prep/`, `web/`, `stats/`, `third_party/` | The original 3DS project, kept for reference and attribution |
| [`README.3ds-upstream.md`](README.3ds-upstream.md) | The upstream 3DS README |

## Limits

- Wii U Menu capture isn't supported yet (games and the HOME Menu are).
- High resolution can't keep up in the busiest games (Mario Kart 8 races skip about half the TV frames).
- Replay writes to the SD card continuously (~5 MB/s), so it is off by default.

## Relationship to the original project

A derivative work of 3DS Recorder by BolgarMaxym97, under the [MIT license](LICENSE). That license and the
notices for bundled third-party components (`third_party/`, `web/vendor/`, `app/assets/fonts/`) are preserved.
New Wii U code and files use the name `wiiu-recorder`; names in the preserved 3DS tree are left as they were.
Please report Wii U issues here and 3DS issues to the original project.

## License

MIT (see [`LICENSE`](LICENSE)). Third-party components keep their own licenses and notices.
