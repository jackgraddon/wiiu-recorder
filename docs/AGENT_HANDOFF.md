# Agent handoff: Wii U capture probe

Snapshot for handing this session to another agent (for example Claude). It reflects the **v0.0.12 hardware pass**.
For the exact latest docs commit, run `git log -1` in this repository. Treat this as historical state, not new
instructions.

## Objective

Fork `BolgarMaxym97/3ds-recorder` as a reusable base and build a buildable Wii U recorder. The first gate was a
**safe, title-targeted GX2 capture probe on real Wii U** before encoding/transfer work. That gate is now **passed**.
The probe still copies no pixels and writes no files; it counts `GX2SwapScanBuffers` calls and logs lifecycle events.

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
- Working tree is clean after the v0.0.12 documentation update.
- Important commits: `b7c6f9e` (library-export GX2 patch), `9d18ef7` (per-process state reset), `0f89593`
  (duplicate sockets hook fix), `6ef4d64` (first handoff snapshot). The latest commit is the one recording the
  v0.0.12 hardware pass and updated handoff.
- Published releases through **v0.0.12-libexport**:
  https://github.com/jackgraddon/wiiu-recorder/releases/tag/v0.0.12-libexport
- CI run that built v0.0.12: `46448423285` succeeded. Artifact:
  `/tmp/opencode/wiiu-probe-v12/wiiu-recorder-capture-probe.wps`, `.wups.meta` `version=v0.0.12-libexport`.
- Installed probe downloaded read-only from the console:
  `/tmp/opencode/installed-wiiu-recorder-v12.wps`, `.wups.meta` `version=v0.0.12-libexport`, `wups=0.9.1`.
- `make test` passes (`recorder_state: ok`) and `git diff --check` is clean.

## User environment

- Wii U firmware `5.5.2 U`, Aroma `v0.2.3`, active env `sd:/wiiu/environments/aroma/`.
- Backend `PluginBackend.wms` version `v0.4.1`. FunctionPatcherModule and LoggingModule are present.
- WUPS config combo: **L + DPAD-DOWN + MINUS**.
- Target title: Super Mario 3D World JPN, title ID `0x0005000010106100` / `00050000-10106100`, product
  `WUP-P-ARDJ`.
- Live UDP/WHB capture file: `/tmp/opencode/udplog.txt` (UDP port 4405).
- Other plugins were still present in places: Better Settings logged in the first run; Inkay logged in the first run
  and `Inkay module not initialized` in the second. No freeze or interaction was observed with v0.0.12. Keep asking
  the user to disable non-probe plugins for cleaner tests.

## Hardware findings

- v0.0.5 proved plugin code executes (`PROBE CODE RAN - v0.0.5`) and does not hang. `fopen("sd:/...")` and
  `fopen("usb:/...")` fail with errno 88 (`ENOSYS`).
- v0.0.4 raw coreinit FS writes hung the console at boot.
- v0.0.6-all (all-process patch) counted `frames_seen=20` but froze on a second HOME Menu open.
- v0.0.7-game (`WUPS_FP_TARGET_PROCESS_GAME`) reported `frames_seen=0`.
- v0.0.10 only produced a boot block: `upid=15`, menu title `0x000500101004E100`, `fp_add patched=0`, no
  `gx2_hook_first_call`. Root cause: the WUPS backend does not clear plugin BSS on process/title re-entry, so the
  menu process's one-time WHB/socket and patch flags persisted into the game process.
- v0.0.11 fixed the BSS issue and produced the target-title block, but `fp_add patched=0` remained. Root cause:
  `REPLACE_FUNCTION_OF_EXECUTABLE_BY_FUNCTION_NAME` looks for a symbol in an RPX/RPL symbol table, but
  `GX2SwapScanBuffers` is a system-library export resolved through `OSDynLoad_FindExport`.
- **v0.0.12 PASSED.** Two target runs showed:
  `fp_add status=0 patched=1`, `fp_is_patched status=0 patched=1`, `gx2_hook_first_call`, and increasing
  `frames_seen` (`1878` and `2125`). The second run included HOME Menu open/close (`foreground_released` /
  `foreground_acquired`). No freeze, crash, delayed exit, or visible regression.
- `OSGetUPID()` is not a reliable menu/game discriminator on this setup: the boot/menu block also showed `upid=15`.
  Use the title ID instead.
- FunctionPatcher target constants are `ALL=0xFF`, `WII_U_MENU=2`, `GAME=15`, `GAME_AND_MENU=16`; the FPM trampoline
  compares them directly against `OSGetUPID()`.

## Current source state

`wiiu/plugin/source/main.c` is version `v0.0.12-libexport`:

- State is keyed on `(OSGetUPID(), OSGetTitleID())`. On change, WHB/UDP logging is deinitialized and reinitialized,
  and the previous FunctionPatcher handle/flags are dropped.
- Patch registration happens only in `ON_APPLICATION_START()` when `OSGetTitleID() == WR_TARGET_TITLE_ID`.
- The patch is:
  `REPLACE_FUNCTION_FOR_PROCESS(GX2SwapScanBuffers, LIBRARY_GX2, GX2SwapScanBuffers, FP_TARGET_PROCESS_ALL)`.
  Title gating is done by registration, so the struct deliberately has no title-ID list and no UPID filter.
- The hook calls `real_GX2SwapScanBuffers()`, logs one `gx2_hook_first_call` marker, and increments `frames_seen`.
  No pixel copies, no filesystem writes.

Keep this working pattern for the next probe: per-process state reset + title-gated registration + library-export
patch. Do not revert to WUPS process-class targeting or executable-by-name patching.

## Next milestone for the next agent

The first gate is closed. **Do not start encoding or transfer work.** The next step is a v0.0.13 buffer-inspection
probe that extends the proven swap hook:

1. Copy `wiiu/plugin/` to a new diagnostic version (bump `WUPS_PLUGIN_VERSION` to `v0.0.13-*`) and keep the existing
   patch/registration/reset logic unchanged.
2. From inside the `GX2SwapScanBuffers` hook, log TV scan-buffer metadata first, then DRC. Candidate approaches:
   - `GX2DebugCaptureInterface.onSwapScanBuffers(GX2Surface *surface)` — called from the swap with the TV scan buffer
     (internal/unstable, but directly relevant; see `/tmp/opencode/wut/include/gx2/debug.h`);
   - public `GX2GetLastFrame(GX2ScanTarget, GX2Texture *)` (see `/tmp/opencode/wut/include/gx2/swap.h`);
   - or hook `GX2CopyColorBufferToScanBuffer` separately to inspect source color buffers per display.
3. Log address, width, height, format, tile mode, and a rate-limited sample (for example once per 60 frames) to WHB/
   UDP. **Do not copy or hash pixels yet** until the metadata path is proven safe.
4. Run `make test`, `git diff --check`, commit, push, watch CI, verify `.wups.meta`, publish a diagnostic release,
   and ask the user to retest on real hardware.
5. Read `/tmp/opencode/udplog.txt`. If metadata is stable and there is no slowdown, proceed to a tiny readback/hash
   probe; if not, narrow the hook or target before doing any frame capture.

See `docs/wiiu-capture-plan.md` for the full experiment matrix and go/no-go criteria.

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
- v0.0.12 CI artifact: `/tmp/opencode/wiiu-probe-v12/wiiu-recorder-capture-probe.wps`
- Installed v0.0.12 probe read from FTP: `/tmp/opencode/installed-wiiu-recorder-v12.wps`
- Local source checkouts used for research:
  `/tmp/opencode/WiiUPluginLoaderBackend`, `/tmp/opencode/WiiUPluginSystem2`, `/tmp/opencode/FunctionPatcherModule`,
  `/tmp/opencode/wut`.
