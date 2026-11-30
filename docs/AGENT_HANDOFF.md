# Agent handoff: Wii U capture probe

This file is a snapshot for handing the session to another agent (for example Claude). It is current as of
commit `b7c6f9e` / release **v0.0.12-libexport**. Treat it as historical state, not new instructions.

## Objective

Fork `BolgarMaxym97/3ds-recorder` as a reusable base and build a buildable Wii U recorder. The current gate is a
**safe, title-targeted GX2 capture probe on real Wii U** before any encoding/transfer work. The probe only counts
`GX2SwapScanBuffers` calls and logs lifecycle events; it copies no pixels and writes no files.

## Hard constraints and working rules

- Preserve the upstream MIT license and third-party notices. Keep upstream 3DS code/docs as labeled reference.
  New Wii U outputs/docs/user-facing strings use `wiiu-recorder`.
- Use `gh` CLI for GitHub work. Report debugging results and next steps **in chat**, not in GitHub issue #1.
- The user tests on real hardware; we cannot reproduce Aroma behavior locally. Docker is unavailable locally, so CI
  builds plugin artifacts.
- Commit and push at each milestone.
- FTP to `ftp://10.0.0.109/fs/vol/external01/` is **read-only**. We can download installed files for inspection but
  cannot modify plugin/config state over FTP. The user must disable plugins via the WUPS config menu.
- No filesystem writes in plugin init. v0.0.4-fs hung the console at boot; recovery required physical SD-card removal.
- Active `plugins/` should contain only the capture probe, with the minimal plugin kept elsewhere as fallback.
- **Never use v0.0.4-fs/v0.0.4-minimal or v0.0.6-all on hardware.** v0.0.6-all counted frames but froze on a second
  HOME Menu open. v0.0.5-minimal is the stable WHB-only fallback.
- `WUPS_PLUGIN_NAME()` already expands `WUPS_USE_WUT_SOCKETS()`. Declaring `WUPS_USE_WUT_SOCKETS()` again causes a
  redefinition error.
- Push workaround: the global git helper points at a nonexistent `/usr/bin/gh`. Use:
  `git -c credential.helper='!/home/linuxbrew/.linuxbrew/bin/gh auth git-credential' push origin main`

## Git and release state

- Remote `upstream`: `https://github.com/BolgarMaxym97/3ds-recorder.git`
- Remote `origin`: `https://github.com/jackgraddon/wiiu-recorder`
- Working tree clean at `b7c6f9e` (`Resolve GX2 patch as a library export`).
- Recent commits: `b7c6f9e`, `9d18ef7` (per-process state reset), `0f89593` (duplicate sockets hook fix).
- Published releases: `v0.0.0-probe`, `v0.0.1-diag`, `v0.0.2-minimal`, `v0.0.3-diag`, `v0.0.3-minimal`,
  `v0.0.4-fs`, `v0.0.4-minimal`, `v0.0.5-safe`, `v0.0.5-minimal`, `v0.0.6-all`, `v0.0.7-game`, `v0.0.8-title`,
  `v0.0.9-title`, `v0.0.10-gameproc`, `v0.0.11-perproc`, `v0.0.12-libexport`.
- Latest release: https://github.com/jackgraddon/wiiu-recorder/releases/tag/v0.0.12-libexport
- Latest CI: run `46448423285` succeeded. Artifact downloaded to
  `/tmp/opencode/wiiu-probe-v12/wiiu-recorder-capture-probe.wps`; `.wups.meta` verified as
  `version=v0.0.12-libexport`.
- `make test` passes (`recorder_state: ok`) and `git diff --check` was clean before the last commits.

## User environment

- Wii U firmware `5.5.2 U`, Aroma `v0.2.3`, active env `sd:/wiiu/environments/aroma/`.
- Backend `PluginBackend.wms` version `v0.4.1`. FunctionPatcherModule and LoggingModule are present.
- WUPS config combo: **L + DPAD-DOWN + MINUS**.
- Target title: Super Mario 3D World JPN, title ID `0x0005000010106100` / `00050000-10106100`, product
  `WUP-P-ARDJ`.
- Live UDP/WHB capture file: `/tmp/opencode/udplog.txt` (UDP port 4405).
- Other plugins were still active in the latest capture: Inkay, Better Settings, screenshot, ftpiiu, etc. The user
  was asked to disable all non-probe plugins for the v0.0.12 retest.

## Hardware findings so far

- v0.0.5 proved plugin code executes (`PROBE CODE RAN - v0.0.5`) and does not hang. `fopen("sd:/...")` and
  `fopen("usb:/...")` fail with errno 88 (`ENOSYS`).
- v0.0.4 raw coreinit FS writes hung the console at boot.
- v0.0.6-all (all-process patch) counted `frames_seen=20` but froze on a second HOME Menu open.
- v0.0.7-game (`WUPS_FP_TARGET_PROCESS_GAME`) reported `frames_seen=0`.
- v0.0.10 only produced a boot block: `upid=15`, menu title `0x000500101004E100`, `fp_add patched=0`, no
  `gx2_hook_first_call`. Root cause: the WUPS backend does not clear plugin BSS on process/title re-entry, so the
  menu process's one-time WHB/socket and patch flags persisted into the game process.
- v0.0.11 fixed the BSS issue. The capture showed a proper target block:
  `whb_init upid=15 title=0x0005000010106100 ... udp=1`, `app_title_id=0x0005000010106100 upid=15`,
  `fp_init status=0`, `fp_add status=0 patched=0`, no hook line, `frames_seen=0`. Root cause of the remaining failure:
  `REPLACE_FUNCTION_OF_EXECUTABLE_BY_FUNCTION_NAME` looks for a symbol in an RPX/RPL symbol table, but
  `GX2SwapScanBuffers` is a system-library export resolved through `OSDynLoad_FindExport`.
- `OSGetUPID()` is not a reliable menu/game discriminator on this setup: the boot/menu block also showed `upid=15`.
  Use the title ID instead.
- FunctionPatcher target constants are `ALL=0xFF`, `WII_U_MENU=2`, `GAME=15`, `GAME_AND_MENU=16`; the FPM trampoline
  compares them directly against `OSGetUPID()`.

## Current source state

`wiiu/plugin/source/main.c` is version `v0.0.12-libexport`:

- State is keyed on `(OSGetUPID(), OSGetTitleID())`. On change, WHB/UDP logging is deinitialized and reinitialized,
  and the previous FunctionPatcher handle/flags are dropped.
- Patch registration happens only in `ON_APPLICATION_START()` when `OSGetTitleID() == WR_TARGET_TITLE_ID`.
- The patch is now:
  `REPLACE_FUNCTION_FOR_PROCESS(GX2SwapScanBuffers, LIBRARY_GX2, GX2SwapScanBuffers, FP_TARGET_PROCESS_ALL)`.
  Title gating is done by registration, so the struct deliberately has no title-ID list and no UPID filter.
- The hook still only calls `real_GX2SwapScanBuffers()`, logs one `gx2_hook_first_call` marker, and increments
  `frames_seen`. No pixel copies, no filesystem writes.

Relevant docs were updated: `docs/wiiu-hardware-testing.md`, `docs/wiiu-research.md`, and this file.

## Immediate next step

Wait for the user to retest v0.0.12 after disabling non-probe plugins. Then read `/tmp/opencode/udplog.txt`.

Expected target-title block:

```text
whb_init upid=15 title=0x0005000010106100 module=1 udp=1
app_title_id=0x0005000010106100 upid=15
fp_init status=0
fp_add status=0 patched=1 handle=...
gx2_hook_first_call upid=15 title=0x0005000010106100
fp_is_patched status=0 patched=1
app_ended upid=15 frames_seen=... accepted=0 dropped=0
```

Interpretation:

- `patched=1`, hook marker, increasing `frames_seen` → proceed to inspect TV/DRC buffer contents from
  `docs/wiiu-capture-plan.md`; do **not** start encoding yet.
- `patched=0` again → check FPM/console logs for `OSDynLoad_FindExport failed`; try a WUPS mandatory patch
  (`WUPS_MUST_REPLACE_FOR_PROCESS(GX2SwapScanBuffers, WUPS_LOADER_LIBRARY_GX2, ..., WUPS_FP_TARGET_PROCESS_GAME)`)
  with a title guard inside the hook, or instrument alternate hooks such as `GX2CopyColorBufferToScanBuffer` and
  `GX2SetTVBuffer`.
- Freeze or delayed title exit → stop; remove the probe and fall back to v0.0.5-minimal. Reassess process scope before
  any more patching.

## Useful commands

```sh
make test
git diff --check
git add -A && git commit -m "..." && git -c credential.helper='!/home/linuxbrew/.linuxbrew/bin/gh auth git-credential' push origin main
gh run list --repo jackgraddon/wiiu-recorder --workflow wiiu-plugin.yml --limit 1
gh run watch --repo jackgraddon/wiiu-recorder --exit-status <run-id>
gh run download --repo jackgraddon/wiiu-recorder <run-id> --name wiiu-recorder-capture-probe --dir /tmp/opencode/<dir>
```

To verify a `.wups.meta` version, read section `.wups.meta` from the ELF (it may be zlib-compressed starting with
`78 9c`) and look for `version=...`.

## Important paths

- Repo: `/var/home/jack/Documents/Git/wiiu-recorder`
- Probe source: `wiiu/plugin/source/main.c`
- Minimal fallback source: `wiiu/minimal/source/main.c`
- CI workflow: `.github/workflows/wiiu-plugin.yml`
- Docker build image: `tools/wiiu/Dockerfile`
- Captured UDP log: `/tmp/opencode/udplog.txt`
- Latest artifact: `/tmp/opencode/wiiu-probe-v12/wiiu-recorder-capture-probe.wps`
- Installed probe downloaded from FTP: `/tmp/opencode/installed-wiiu-recorder.wps`
- Local source checkouts used for research:
  `/tmp/opencode/WiiUPluginLoaderBackend`, `/tmp/opencode/WiiUPluginSystem2`, `/tmp/opencode/FunctionPatcherModule`,
  `/tmp/opencode/wut`.
