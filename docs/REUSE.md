# Reuse / replace inventory

Scope: the upstream 3DS Recorder tree cloned into this fork. Verdicts:

- **REUSE** — portable as-is, or only its build target needs changing.
- **PORT** — logic is valuable, but formats, geometry, constants or UI must be adapted.
- **REPLACE** — tied to 3DS hardware/Luma/ARM/assets; keep as reference only.

The preserved 3DS tree is not a drop-in port. Capture, system integration and DSP audio all have to be rewritten
for Wii U. The first release should reuse the *tooling and product ideas*, not the 3DS device code.

## First release, in one paragraph

Keep the whole upstream tree as reference. Reuse the host-side converter pattern (`tools/r3dconv`, `web/`) only
after a Wii U recording format exists; reuse `libbench` and `tools/build-web.py` directly. Replace the 3DS
capture/sysmodule/plugin/UI with the WUPS plugin skeleton in `wiiu/`, and drop replay buffer, button overlays,
DSP-specific audio and automatic on-console conversion until capture and storage are proven.

## Area-by-area

| Area | Paths | Verdict | Notes |
|---|---|---|---|
| Wii U plugin skeleton | `wiiu/plugin/`, `wiiu/tests/`, `Makefile` | **REUSE (new)** | Output `wiiu-recorder.wps`; portable state machine tested on host. No capture, file writing or UI yet. |
| Browser converter | `web/index.html`, `web/app.js`, `web/r3d.js`, `web/inputs.js` | **PORT** | No 3DS APIs, but tied to `.r3d`, 400×480 layouts, button bitmasks and the 3DS phone-server contract (`/api/rec`, `/rec/<f>`, `?k=`). WebCodecs + `mp4-muxer` approach is still a good model for phone transfer. |
| Vendored muxer | `web/vendor/mp4-muxer.min.js` | **REUSE** | MIT; notice in `web/vendor/mp4-muxer.LICENSE`. |
| Telemetry / signed updates | `stats/` | **PORT / mostly DROP** | Cloudflare Worker, D1 schema and report format describe the 3DS app and `.cia`/`.3dsx` artifacts. The Wii U fork currently collects no statistics; do not enable it. Support-links code is generic. |
| Host converter | `tools/r3dconv/r3dconv.c`, `tools/r3d2video.py`, `tools/r3d2mp4.sh`, `tools/r3dhuff/`, `tools/codecsim/`, `tools/r3dtest.py` | **PORT** | Best reference for decoding, layouts, trimming and conversion. Pure C/Python; format and 3DS audio assumptions need changing. |
| Web page builder | `tools/build-web.py` | **REUSE** | Python stdlib; inlines scripts and gzips the page for a console server. `--local` mode is directly usable. |
| Codec core | `codec/source/codec.c`, `codec/source/huff.c`, `codec/include/*.h` | **REUSE (decoder) / PORT (encoder)** | Portable C99. XR32/Q565/C420/Huffman are useful if the new intermediate format stays similar; encoders were tuned for 3DS framebuffer layouts. |
| Pixel conversion | `codec/source/convert.c` | **PORT** | Formats mirror 3DS `GSPGPU_FramebufferFormat`; Wii U scan buffers use different tiling/format semantics. |
| Input overlay | `codec/source/inputs.c`, `web/inputs.js` | **REPLACE** | Drawing algorithm reusable; 3DS buttons/touch are not. |
| ARM assembler codecs | `codec/source/{q565,c420,convert}_arm.s` | **REPLACE / DROP** | ARM11; not usable on PowerPC. |
| Console MP4 pipeline | `prep/` | **PORT / DROP for v1** | Portable C producer/consumer/writer, MP4 muxing, minih264 + vo-aacenc; 3DS geometry/timing and DSP audio throughout. First release should convert elsewhere. |
| Join / replay | `prep/source/join.c`, `prep/source/unwrap.c` | **PORT / DROP for v1** | Crash-safe splitting/joining is a good pattern; ring replay is explicitly out of first-release scope. |
| Benchmarking | `libbench/` | **REUSE** | Host mode via `-DBENCH_HOST`; only the tick source changes on Wii U. Useful for the capture benchmark. |
| Host tests | `tests/host/`, `tests/pcconv/`, `tests/web/` | **REUSE / PORT** | Portable codec/format tests are reusable; 3DS-policy tests (Luma, applets, FCRAM) are not. |
| 3DS capture & integration | `sysmod/`, `plugin/`, `spike/`, `app/source/{recorder,prepare,player,ui,gallery,net,server,stats,update,config,...}.c` | **REPLACE** | Luma sysmodule, svc/DSP/GSP, citro2d UI, 3DS Wi-Fi and SD stack. Study the behaviour, write Wii U equivalents. |
| 3DS assets/build | `app/Makefile`, `app/cia.rsf`, `app/assets/`, `tools/{dkp.sh,Dockerfile,make-art.sh,make-fonts.sh,logo.py,cia_version.py}`, `tools/azahar/` | **REPLACE** | devkitARM/CIA/banner/font tooling; replaced by devkitPPC/wut/WUPS and new assets. |
| DSP diagnostics | `tools/{dspcheck.py,dspraw.py,spikecheck.py}` | **REPLACE** | 3DS DSP memory addresses and dumps. |
| Promo tooling | `tools/promo/` | **REPLACE** | Remotion/React promo video; not part of the recorder. |

## 3DS hardware-specific detail (replace list)

| Area | Path groups | 3DS-only mechanism | Verdict |
|---|---|---|---|
| Capture / video | `sysmod/source/main.c`, `sysmod/source/{front.h,appletguard.h,plgring.h,shared.h}`, `tests/benchplugin/Sources/{recorder.cpp,dmaprobe.cpp,homeprobe.cpp,fbaddr.h}`, `app/source/player.c` | PDC/LCD registers, VRAM/FCRAM addresses, `svcStartInterProcessDma`, Luma SVCs `0xA0/0xA1/0xB3`, CTRPF OSD hooks, `svcConvertVAToPA`, `C3D_SyncDisplayTransfer` | **REPLACE** with the GX2/WUPS capture probe |
| Audio | `sysmod/source/main.c` (`PollAudio`), `app/source/player.c`, `app/source/lid.c` | DSP virtual address/regions, `ndsp*`, `DSP_FlushDataCache`, `dspfirm.cdc`, PTMU shell state | **REPLACE**; separate AX/`snd_core` probe later |
| Input / hotkeys | `app/source/main.c`, `sysmod/source/main.c`, `tests/benchplugin/Sources/main.cpp`, `spike/launcher/source/main.c` | `hid*`, HID shared memory, raw PAD MMIO, Luma plugin keys | **REPLACE** with WUPS button-combo API |
| SD / storage | `sysmod/source/main.c`, `app/source/{recorder.c,prepare.c,config.c,server.c,stats.c}`, `tests/benchplugin/Sources/sdio.{c,h}`, `tests/sdbench/source/main.c` | `FSUSER_*`, `ARCHIVE_SDMC`, `sdmc:/3ds/recorder/…` | **PORT** concepts (preallocation, rotation, error handling); Wii U FS backend |
| Network / server | `app/source/{server.c,net.c,stats.c,update.c}`, `app/source/stats.h`, `tests/wifibench/source/main.c` | `httpc*`, `socInit`, `AM_*` CIA install | **PORT** HTTP/phone-server design; replace libctru calls |
| UI / gallery / i18n | `app/source/{app.c,main.c,i18n.h,player.c,prepare.c}`, `app/source/lang/*.c`, `app/source/server.c` | `gfxInitDefault`, C2D/C3D, `gspWaitForVBlank` | **REPLACE**; first release uses plugin config/status only |
| Startup integration | `plugin/source/{main.c,start.s}`, `plugin/{Makefile,3gx.ld,*.plgInfo}`, `sysmod/source/{autostart.h,shared.h,appletguard.h,plgring.h}`, `app/source/recorder.c`, `spike/{launcher,sysmod-probe}/**` | Luma `.3gx`, sysmodule title `0004013000F1D302`, Rosalina plugin ring, `svcControlService` | **REPLACE** with Aroma/WUPS lifecycle hooks |
| Codec usage | `sysmod/source/main.c`, `spike/sysmod-probe/source/main.c`, `tests/arm/*`, `tests/benchplugin/Sources/{recorder.cpp,microbench.cpp}` | XR32/Q565/C420 with ARM11 asm and 3DS conversion layer | **PORT** C format logic; **REPLACE** ARM asm and conversion |
| Build outputs | `app/Makefile`, `plugin/Makefile`, `sysmod/Makefile`, `compile_flags.txt`, `tools/Dockerfile`, `docs/building.md`, tests/spike Makefiles | devkitARM, `3gxtool`, `makerom`; `3ds-recorder.3dsx/.cia`, `rec3ds.cxi`, `rec3ds-launch.3gx`, bench `.3gx` | **REPLACE** with `wiiu-recorder.wps` / devkitPPC + wut + WUPS |

## Dependency license and portability checklist

| Component | License / notice | Portable? | Decision |
|---|---|---|---|
| Upstream project | MIT, `LICENSE` (`Copyright (c) 2026 BolgarMaxym97`) | — | Kept unchanged; fork is MIT. Preserve attribution in derivative work. |
| minih264 | CC0 1.0, `third_party/minih264/LICENSE` and `README.md` | Plain C plus ARM11 `USADA8` path | Do not assume it runs or is fast enough on PowerPC. Benchmark before carrying over; notice must stay. |
| vo-aacenc | Apache 2.0, `third_party/vo-aacenc/COPYING`, `NOTICE`, `aacenc/NOTICE`, `common/NOTICE`, `MODULE_LICENSE_APACHE2`, `patent_disclaimer.txt` | Plain C (NEON paths removed) | Portable C, but the patent disclaimer must be preserved. Audio comes after dependable video. |
| Monocypher 4.0.2 | BSD-2-Clause / CC0, `third_party/monocypher/monocypher.LICENCE.md` + per-file SPDX | Portable C | Usable if an update/signature scheme is ported; notice per file. |
| qrcodegen | MIT notice in `third_party/qrcodegen/qrcodegen.[ch]` | Portable C | Directly reusable for QR access to the phone page. |
| mp4-muxer 5.1.3 | MIT, `web/vendor/mp4-muxer.LICENSE` | Browser JS | Directly reusable. |
| Inter / Noto fonts | SIL OFL, `app/assets/fonts/OFL.txt`, `OFL-NotoSansCJK.txt` | Font files | Reusable if the UI is ported; keep notices with the assets. |
| WUPS / libwups | LGPL-3.0 ([upstream](https://github.com/wiiu-env/WiiUPluginSystem)) | Wii U only | Link against the installed library; do not copy its sources into this MIT tree. |
| ScreenshotWUPS | GPL-3.0 | Wii U only | Useful reference for GX2 capture techniques; do not copy code into this fork. Only approach and API names are documented in `docs/wiiu-capture-plan.md`. |
| `stats/` npm deps | MIT, Apache-2.0, MPL-2.0, LGPL-3.0-or-later, ISC/BSD and mixed entries in `stats/package-lock.json` | Host/build only | Not vendored as source here; review before enabling telemetry. |
| `tools/promo/` npm deps | Mostly MIT plus Apache-2.0, Zlib, ISC, MPL-2.0 and "SEE LICENSE IN LICENSE.md" entries | Host only | Promo tooling, not shipped with the plugin. |

No bundled library licence was removed or rewritten during the fork. WUPS headers and Makefiles are referenced,
not vendored; the public `example_plugin` Makefile from the LGPL-3.0 WiiUPluginSystem project was used only as a
build-pattern reference for `wiiu/plugin/Makefile`.

## Renaming map

| Old | New in this fork |
|---|---|
| project name / branding | `wiiu-recorder` in new code, docs and user-facing plugin strings |
| plugin build output | `wiiu-recorder.wps` (`wiiu/plugin/Makefile`) |
| preserved upstream outputs | `3ds-recorder.cia`, `rec3ds.cxi`, `rec3ds-launch.3gx` — intentionally unchanged in the reference tree |
| upstream READMEs | `README.3ds-upstream.md`, `README.3ds-upstream.uk.md` — preserved intact except for their renamed language cross-links, with new Wii U `README.md` at the root |
| upstream docs | labelled "upstream 3DS documentation" at the top of each file |

Main rename sites in the preserved tree (intentionally **not** rewritten): `app/Makefile` (`TARGET`,
`APP_TITLE`, embedded `.cxi`/`.3gx`), `plugin/Makefile` + `plugin/rec3ds-launch.plgInfo`, `sysmod/Makefile`,
`app/source/recorder.h` and `app/source/main.c` (`/3ds/recorder/…`, self path), `app/source/i18n.h` and
`app/source/lang/*.c`, `app/source/{app.c,config.c,net.c,server.c,stats.c,stats.h,update.c,player.c}`
(branding, URLs, `User-Agent`), `sysmod/source/{main.c,shared.h}`, `plugin/source/main.c`, `spike/**`,
`tests/benchplugin/**`, `tests/{sdbench,wifibench,mcuprobe}/**`, `tools/Dockerfile` (`3dsrec-dev`).

Historical identifiers inside preserved upstream sources (`rec3ds`, `/3ds/recorder/…`, upstream URLs, title IDs)
are kept so those sources remain buildable and correctly attributed.
