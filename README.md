# wiiu-recorder

**Status: early fork, no recording yet.** This repository is a fork of
[3DS Recorder](https://github.com/BolgarMaxym97/3ds-recorder) used as a starting point for a Wii U recorder.
The capture path on Wii U is still unproven, so this tree currently contains:

- a **preserved 3DS source tree** (the original project, including its licenses and third-party notices), kept as
  design reference and as the source of the reusable host-side tools;
- a **buildable Aroma/WUPS plugin skeleton** in [`wiiu/`](wiiu/) that produces `wiiu-recorder.wps` and has a
  host-tested recorder state machine;
- a documented [reuse/replace inventory](docs/REUSE.md) and [capture feasibility plan](docs/wiiu-capture-plan.md).

It does **not** capture, encode, save, or transfer recordings yet. Claims about "whole console" capture are
deliberately absent until they are demonstrated on hardware.

## Layout

| Path | Role |
|---|---|
| [`wiiu/plugin/`](wiiu/plugin/) | New WUPS capture probe; output `wiiu-recorder.wps` |
| [`wiiu/minimal/`](wiiu/minimal/) | Minimal WUPS load test; output `wiiu-recorder-minimal.wps` |
| [`wiiu/tests/`](wiiu/tests/) | Host tests for the portable recorder state machine |
| [`docs/REUSE.md`](docs/REUSE.md) | What is reused, ported, replaced, or dropped from 3DS Recorder |
| [`docs/wiiu-capture-plan.md`](docs/wiiu-capture-plan.md) | TV/GamePad capture experiments and go/no-go criteria |
| [`docs/wiiu-hardware-testing.md`](docs/wiiu-hardware-testing.md) | What to collect from a real Wii U for the first probe |
| [`docs/wiiu-building.md`](docs/wiiu-building.md) | Toolchain, build, install, and test instructions |
| [`docs/wiiu-research.md`](docs/wiiu-research.md) | Aroma/WUPS and WHB logging notes distilled from the Wii U guide |
| [`docs/AGENT_HANDOFF.md`](docs/AGENT_HANDOFF.md) | Session snapshot for handing work to another agent |
| `app/`, `plugin/`, `sysmod/`, `spike/` | Original 3DS code, preserved for reference |
| `codec/`, `prep/`, `web/`, `stats/`, `tools/`, `third_party/` | Upstream host-side code and bundled components (see inventory) |
| [`README.3ds-upstream.md`](README.3ds-upstream.md) | Upstream README, preserved unchanged apart from its renamed language cross-link (also `.uk.md`) |

## Naming policy

New Wii U code, build outputs, documentation, and user-facing strings use **`wiiu-recorder`**. Names in the
preserved 3DS tree (`3ds-recorder`, `rec3ds`, `/3ds/recorder/…`, upstream URLs, upstream READMEs) are left intact:
they are historical identifiers, build outputs for the 3DS target, and attribution. Renaming them in place would
make the reference build incorrect and would blur the provenance of the original work.

## First milestone

Prove stable **TV framebuffer capture and file saving** on real hardware:

1. build the capture probe described in [`docs/wiiu-capture-plan.md`](docs/wiiu-capture-plan.md);
2. test TV and GamePad buffers in several games, the HOME Menu, and the Wii U Menu;
3. measure frame rate, dropped frames, memory, and impact on the game;
4. only then add sustained raw-frame writing and decide on an encoder.

Audio, phone transfer, QR codes, replay buffer, button overlays, and automatic conversion come later.

## Relationship to the original project

This is a derivative work of 3DS Recorder by BolgarMaxym97, licensed under the
[MIT license](LICENSE). That license and the separate notices for bundled third-party components
(`third_party/`, `web/vendor/`, `app/assets/fonts/`) are preserved unchanged. Where upstream documentation is
still useful, it is linked with an explicit "upstream 3DS" label. Please report Wii U-specific issues here and
upstream 3DS issues to the original project.

## Quick start

```sh
make test              # host tests, no Wii U toolchain needed
make wiiu-plugin       # requires devkitPPC + wut + WUPS; produces wiiu/plugin/wiiu-recorder.wps
```

See [`docs/wiiu-building.md`](docs/wiiu-building.md) for the toolchain and SD-card installation steps.

## License

MIT (see [`LICENSE`](LICENSE)). Third-party components keep their own licenses and notices.
