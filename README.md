<p align="center"><img src="wiiu/viewer/assets/brand/splash-tv.png" alt="Riiplay" width="640"></p>

# Riiplay

Riiplay records your Wii U gameplay and keeps the clips in a library that looks like it shipped with the console. It comes in two parts.

- Capture Plugin is an [Aroma](https://aroma.foryour.cafe/) plugin. It records the TV and GamePad screens with sound and saves them to the SD card. A Replay buffer holds the last 15 seconds to 2 minutes, so you can save a moment after it happens.
- Riiplay is a Wii U Menu app for your library. Browse, play, title, tag, and favorite recordings, all in the style of the Wii U's own system apps.

A desktop tool converts recordings to MP4 for sharing.

It's inspired by [3DS Recorder](https://github.com/BolgarMaxym97/3ds-recorder) and follows the same plan. Capture cheaply on the console, store compressed frames on the SD card, convert on a computer.

## What it does

- Records the TV and GamePad as separate videos, each with its own sound. The GamePad speaker is recorded on its own. In the HOME Menu, its sound is mixed into the TV audio.
- Keeps recording through the HOME Menu as well as in games.
- Replay always records the last N seconds, and a button combo saves them as a clip. Markers flag moments in a longer recording.
- Stays light on the game. The GPU shrinks each frame before the CPU touches it, and compression runs on two cores. Mario Kart 8 at 200cc holds about 58-59 fps while recording, with roughly 1% of TV frames skipped.
- Puts its settings in the Aroma menu (<img src="docs/assets/buttons/l.svg" height="20" align="absmiddle" alt="L"> + <img src="docs/assets/buttons/dpad-down.svg" height="20" align="absmiddle" alt="D-pad Down"> + <img src="docs/assets/buttons/minus.svg" height="20" align="absmiddle" alt="Minus">). Change button combos, frame rate (10, 15, or 20 fps), TV resolution (Standard 640x360 or High 960x540), quality (Fast, Smaller, or Lossless), screens, Replay length, and more.
- Shows a library on the GamePad. Switch between All Recordings, Clips, and Favorites, and sort or filter by game or tag. The TV shows details for the selected recording. You can title, tag, favorite, or delete anything. Playback puts the TV video on the TV and the GamePad video on the GamePad, with a draggable playhead and marker jumps. Touch and buttons both work, in light and dark themes.
- Can bring the Nintendo TVii icon back to the Wii U Menu and make it open Riiplay (experimental). The patch lives in memory only, and nothing is written to system storage.
- Converts recordings to MP4 on a computer. The recording's title, game, and tags go into the MP4 metadata. A button overlay and marker clips are optional.

Recordings are folders of 5-second `.rwu` parts in `sd:/wiiu-recorder/`. The format is documented in [`tools/wiiu/rwu2raw.c`](tools/wiiu/rwu2raw.c).

## Install

1. Extract `wiiu-recorder-sd.zip` to the root of the SD card. It's laid out like the card, with the Capture Plugin at `wiiu/environments/aroma/plugins/wiiu-recorder.wps` and Riiplay at `wiiu/apps/wiiu-recorder-viewer.wuhb`. You can also copy those two files yourself.
2. Reboot the console. Riiplay appears on the Wii U Menu.
3. In a game, press <img src="docs/assets/buttons/r.svg" height="20" align="absmiddle" alt="R"> + <img src="docs/assets/buttons/r-stick.svg" height="20" align="absmiddle" alt="right stick click"> to start or stop recording. <img src="docs/assets/buttons/l.svg" height="20" align="absmiddle" alt="L"> + <img src="docs/assets/buttons/r-stick.svg" height="20" align="absmiddle" alt="right stick click"> saves a Replay clip when Replay is on. On a Wii Remote, hold <img src="docs/assets/buttons/one.svg" height="20" align="absmiddle" alt="1"> + <img src="docs/assets/buttons/two.svg" height="20" align="absmiddle" alt="2"> + <img src="docs/assets/buttons/dpad-down.svg" height="20" align="absmiddle" alt="Down"> to record and press <img src="docs/assets/buttons/one.svg" height="20" align="absmiddle" alt="1"> + <img src="docs/assets/buttons/two.svg" height="20" align="absmiddle" alt="2"> to save a clip.

[`docs/wiiu-usage.md`](docs/wiiu-usage.md) covers every setting, Riiplay's controls, and conversion.

## Convert to MP4

Download Riiplay Converter from the [latest release](https://github.com/jackgraddon/wiiu-recorder/releases/latest). Pick the file for your system:

- Windows: `riiplay-converter-windows-x64.zip`
- macOS: `riiplay-converter-macos-arm64.zip` (Intel Macs use `-macos-x64`)
- Linux: `riiplay-converter-linux-<arch>.tar.gz`

ffmpeg is bundled, so there's nothing else to install. Open a recording folder or the SD card's `wiiu-recorder` folder (on a Mac you can also drop it on the app's icon). Tick the recordings, choose TV or GamePad, set the button overlay and marker clips if you want them, and press **Convert**. [`docs/wiiu-usage.md`](docs/wiiu-usage.md#riiplay-converter-desktop-app) has the details.

From a checkout you need a C compiler and ffmpeg. Copy the recording folder off the SD card, then run:

```sh
python3 tools/wiiu/rwu2mp4.py path/to/000500001010EC00-32A0A27D/              # -> ...-tv.mp4, ...-gamepad.mp4
python3 tools/wiiu/rwu2mp4.py path/to/recording/ --buttons --markers=20       # button overlay, clips at markers
```

## Build

You need devkitPro with devkitPPC, wut, WUPS, libfunctionpatcher, and libnotifications. Riiplay also needs SDL2.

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
| [`codec/`](codec/) | Frame codecs shared by the plugin, the Viewer and the tools (q565 lossless, c420 4:2:0), adapted from 3DS Recorder |
| [`tools/wiiu/`](tools/wiiu/) | `rwu2raw` decoder, `rwu2mp4.py` converter, log and frame receivers; `converter/` is the Riiplay Converter desktop app |
| [`docs/`](docs/) | [Usage](docs/wiiu-usage.md), [building](docs/wiiu-building.md), [hardware findings](docs/wiiu-hardware-testing.md), [platform research](docs/wiiu-research.md), [roadmap](docs/wiiu-roadmap.md), [Riiplay console checks](docs/wiiu-viewer-test-notes.md) |

## Limits

- Wii U Menu capture isn't supported yet. Games and the HOME Menu are.
- High resolution can't keep up in the busiest games. Mario Kart 8 races skip about half the TV frames.
- Replay writes to the SD card continuously (about 5 MB/s), so it's off by default.

## Credits

[3DS Recorder](https://github.com/BolgarMaxym97/3ds-recorder) by BolgarMaxym97 is the inspiration here. It's still active and growing, so take a look if you own a 3DS. The frame codecs in [`codec/`](codec/) are adapted from it, which is why its copyright notice stays in the [MIT license](LICENSE).

## License

MIT (see [`LICENSE`](LICENSE)).
