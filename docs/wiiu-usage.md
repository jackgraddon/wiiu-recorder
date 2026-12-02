# Using wiiu-recorder (v0.6.1)

1. Copy `wiiu-recorder.wps` to `sd:/wiiu/environments/aroma/plugins/` and reboot.
2. In any game, press **R + right stick click** to start recording. An on-screen notification confirms each
   start, stop (with length and size) and error, and the GamePad buzzes too (once on start, twice on stop, long on
   an error). The first recording after launching a game shows "preparing SD card..." for a few seconds; presses
   during that time are ignored.
3. Press the combo again to stop. Recordings also stop automatically after the configured length, before a file
   reaches the FAT32 size limit, or when you close the game (the file is finished first).
4. Recordings are saved as folders: `sd:/wiiu-recorder/<title id>-<time>/part-0001.rwu, part-0002.rwu, ...`
   (5-second parts). Convert them with the [Riiplay Converter](#riiplay-converter-desktop-app) app, or from a
   checkout (needs `cc` and `ffmpeg`):

   ```sh
   python3 tools/wiiu/rwu2mp4.py 0005000010106100-XXXXXXXX
   ```

   Older single `.rwu` files still convert the same way.

## Riiplay Converter (desktop app)

A small app for Windows (x64), macOS (Apple silicon, Intel) and Linux (x86_64, arm64) that converts recordings to MP4, with its own
ffmpeg inside. Download it from the [latest release](https://github.com/jackgraddon/wiiu-recorder/releases/latest):

- **Windows**: unzip `riiplay-converter-windows-x64.zip` anywhere and run `riiplay-converter\riiplay-converter.exe`.
  It isn't signed, so SmartScreen may say "Windows protected your PC": click **More info** → **Run anyway**.
- **macOS**: unzip `riiplay-converter-macos-arm64.zip` (Intel Macs: `riiplay-converter-macos-x64.zip`) and move **Riiplay Converter** to Applications. It isn't
  notarized, so the first time right-click it → **Open** → **Open** (or run
  `xattr -dr com.apple.quarantine "/Applications/Riiplay Converter.app"`).
- **Linux**: `tar xzf riiplay-converter-linux-x64.tar.gz` (or `-arm64`), then run `riiplay-converter/riiplay-converter`.
  Needs glibc 2.35+ (Ubuntu 22.04, Debian 12, Fedora 36 or newer).

Then:

1. **Open Folder…** a recording folder, the `wiiu-recorder` folder on the SD card (or the SD card itself), or
   **Open .rwu File…** for an older single-file recording. On a Mac you can also drop any of these on the app's icon.
2. Pick recordings in the list (shift/cmd/ctrl-click for several); it shows each one's game, title, length and screens.
3. Choose the options: **TV** and/or **GamePad** (one MP4 each), **Show GamePad buttons on the TV video**
   (`--buttons`), and **Also cut a clip at each marker** with how many seconds before it (`--markers=N`; markers
   added in Riiplay count too). MP4s are saved next to each recording, or wherever **Save To…** points.
4. **Convert**. The bar shows progress per recording and the log what was written; **Show MP4s** opens the folder.

The MP4s are the same as `rwu2mp4.py` makes: H.264 (CRF 18) with AAC sound, and the title, game and tags from Riiplay
in the metadata. Converting from the SD card works but is slow; copy the folders to the computer first for speed.

`riiplay-converter --convert FOLDER [--buttons] [--markers=N]` converts without the window (Linux; on a Mac the
binary is `Riiplay Converter.app/Contents/MacOS/riiplay-converter`; on Windows `riiplay-converter.exe`, which prints
nothing since it's a window app, so check the MP4s). Build it yourself with
`tools/wiiu/converter/build.sh` (macOS, Linux, or Windows in an MSYS2 UCRT64 shell: needs Python 3 with Tk, `cc`, `nasm`, `git`, `curl`), or for Linux
from any machine with `docker buildx build -f tools/wiiu/converter/Dockerfile -o out .`; the release workflow
builds and attaches both.

## Replay

Set **Replay** to 15 s – 2 min. About 15 s after a game starts, the recorder begins capturing continuously into
`sd:/wiiu-recorder/.work/` and keeps only the last Replay length (plus up to one 5 s part). Press **L + right stick click** to save it as a clip folder ending in `-replayN`. "Saving clip..." appears immediately and turns into
"clip saved: last 0:30" when it is done. Every press is its own clip (presses within 1.5 s count as one), and each
clip ends at the moment you pressed. Saving is instant unless footage overlaps an earlier clip or a running
recording; that part is copied in the background, so the clip takes a little longer to confirm.

- The save combo also works while the HOME Menu is open (the clip is confirmed when you return to the game).
- You can still press the record combo during Replay; that recording is kept as its own folder and Replay carries on.
- **Save while recording** (setting): *Save a clip*, *Add a marker*, or *Clip + marker* (default). With
  Replay off, the save combo always adds a marker during a recording. Markers cost nothing on the console; convert
  with `--markers` (or `--markers=20` for 20 s) to also cut a clip ending 2 s after each marker.
- **Clip overlap** (setting): *Allow* lets a clip overlap the previous one (the overlap is copied);
  *Start after last clip* begins each clip where the last one ended, so nothing is ever copied.
- A clip always covers the full Replay length, even if part of it is already in an earlier clip or in a running
  recording: those parts are copied (only then does saving cause extra SD writes, up to ~150 MB for 30 s of both
  screens), everything else is moved instantly.
- Replay writes to the SD card the whole time it is on (~5 MB/s for both screens at 15 fps, ~18 GB an hour), so it
  is off by default. "Half" GamePad rate or TV-only cuts that.
- Replay needs the recorder's game memory (~15 MB) from 15 s after launch, not just when you record.

   A recording of both screens produces `...-tv.mp4` and `...-gamepad.mp4`. Add `--buttons` to draw the
   recorded GamePad buttons and sticks in the corner of the TV video.

The GamePad and Pro Controller use the combos above; Wii Remotes (which have no stick to click) have their own
hold-for-1-second combos, and the Wii Remote that pressed one gets the rumble feedback.

## Settings (WUPS menu: L + DPAD-DOWN + MINUS → wiiu-recorder)

Menu names are kept short (v0.8.1); this table says what each one does.

| Setting | What it does | Options | Default |
|---|---|---|---|
| Enabled | Turns the recorder on or off | on / off | on |
| Record | Start / stop a recording | any button combo | R + right stick click |
| Replay buffer | Always records the last N seconds so a clip can be saved after the fact | Off / 15 s / 30 s / 1 min / 2 min | Off |
| Save clip | Saves the Replay buffer as a clip | any button combo | L + right stick click |
| Wiimote record (hold) | Wii Remote start / stop, held 1 s | any combo | 1 + 2 + D-pad Down |
| Wiimote save clip (hold) | Wii Remote save clip, held 1 s | any combo | 1 + 2 |
| Clip overlap | *Allow*: a clip is always full length (overlap with the last clip is copied); *Start after last clip*: nothing is ever copied | Allow (full length) / Start after last clip | Allow |
| Save while recording | What the save combo does during a recording | Save a clip / Add a marker / Clip + marker | Clip + marker |
| Screens | Which screens to record | TV / GamePad / TV + GamePad | TV + GamePad |
| GamePad fps | GamePad frame rate relative to the TV | Same as TV / Half (less SD use) | Half |
| Frame rate | TV frame rate | 10 / 15 / 20 fps | 15 fps |
| Resolution (on game restart) | *Standard*: TV 640x360, GamePad 426x240. *High*: TV 960x540, GamePad 640x360 (lighter games only: MK8 races drop ~half the TV frames). Applies from the next game start | Standard (TV 640x360) / High (TV 960x540) | Standard |
| Quality | *Fast*: 4:2:0 lossy, quickest (best for busy games). *Smaller*: lossless minus 1 bit/channel. *Lossless*: exact | Lossless / Smaller (slightly lossy) / Fast (lossy, for busy games) | Fast |
| Max length | Stops a recording after this long | 5 / 10 / 15 min | 10 min |
| Record inputs | Stores GamePad buttons/sticks with each frame (drawn with `--buttons`) | on / off | on |
| Pre-warm SD | Does the ~10 s / 20 MB SD warm-up in the background ~15 s after a game starts, so the first recording starts instantly | on / off | off |
| Debug log | Writes `sd:/wiiu-recorder/wiiu-recorder.log` (useful for bug reports) | on / off | off |
| TVii icon opens Riiplay | Shows the Nintendo TVii icon on the Wii U Menu and makes it open the viewer app. Takes effect the next time the Wii U Menu starts. **Tested only on firmware 5.5.2 USA — use at your own risk** (see below) | on / off | off |
| Speed test | Diagnostic: turns off parts of the capture pipeline; resets on reboot | Off / Copy only / Copy + scale / Old copy / Ctx switch / No texture / 8-bit | Off |
| SD speed test | Runs once before the next recording (~30 s), result shown on screen | turn on | off |
| Reset settings | Resets everything to defaults when the menu closes | turn on | off |

## About the SD card

- The first ~20 MB written in a session go slowly on the cards tested, so the first recording after a game starts
  warms the card up by writing and deleting a 20 MB scratch file (or turn on "Pre-warm SD").
  That is negligible wear; recording itself writes ~200–250 MB a minute for both screens, like any video recorder.
- Use a decent card with free space. If the console loses power mid-recording, the file is cut short but the frames
  before that still convert.

## Current limits

- Audio: 48 kHz 16-bit stereo. The TV video gets the TV sound; the GamePad video gets the GamePad speaker's sound
  (in the HOME Menu, whose navigation sounds play on the GamePad, they are also mixed into the TV audio). Converted MP4s get an AAC track automatically.
- Button overlay covers the GamePad only (not Pro Controllers or Wii Remotes).
- If the SD card falls behind while recording both screens, GamePad frames are skipped first so the TV stays
  smooth. Choosing "Half" for the GamePad frame rate makes this much less likely.
- Games, plus the HOME Menu while a recording or Replay is running (always on). Not the Wii U Menu or
  system apps. HOME Menu audio is recorded too (v0.5.5, experimental).
- Output is downscaled to at most 640 wide (720p → 640×360, 1080p → 640×360, GamePad 854×480 → 426×240).
- Needs game memory for the first recording in a session: ~11 MB for the TV, ~3.3 MB more for the GamePad. If a
  screen can't be set up, a notification says so and the other screen is still recorded.
- Source formats supported: R10G10B10A2, RGBA8 and sRGB RGBA8 TV buffers without MSAA.

## TVii icon → Riiplay (optional, experimental)

With **TVii icon opens Riiplay** on, the plugin re-shows the Nintendo TVii icon on the Wii U Menu and tapping it
opens Riiplay (`sd:/wiiu/apps/wiiu-recorder-viewer.wuhb`) instead of the discontinued TVii.

- Everything happens in memory while the Wii U Menu runs; nothing on the console's system storage is changed.
  Turning the setting off (and restarting the Menu) puts everything back.
- It changes one instruction in the Wii U Menu, found by its exact bytes. If your Menu version doesn't match, the
  plugin leaves it alone (the debug log says `check function at 00000000 (hits=0)`).
- **Tested only on firmware 5.5.2 USA.** Other versions or regions may not show the icon, or in the worst case
  could freeze the Wii U Menu at start-up; if that happens, turn the setting off from the plugin menu or delete
  `wiiu-recorder.wps` from the SD card on a computer.
- Started this way, Riiplay opens without its splash screen.

## Viewer app (optional)

`wiiu-recorder-viewer.wuhb` in `sd:/wiiu/apps/` shows up on the Wii U Menu as **Recorder Viewer**.

- **Starting up**: "Looking for new recordings" reads each recording the app hasn't seen before once (its
  thumbnail, length, size and markers) and saves that in the recording's `info.txt`, so later launches only process
  new ones. The bar and time estimate cover just those.
- **Two screens**: the GamePad shows the grid (touch a recording to select it, touch it again to play, drag to
  scroll, tap the button hints at the bottom); the TV shows the selected recording in detail.
- **Library**: A play, X details, Y favorite, + sort & filter, - select (then A to select, X for actions on the
  selection: tag, favorite, delete). The header shows the sort/filter and free SD space.
- **Details** (X): play, edit title, edit tags, favorite, delete (with confirmation; frees the space at once). Titles
  and tags are typed on the Wii U's own keyboard.
- **Player**: A pause, L/R 5 s, ZL/ZR 30 s (jumps land on 5-second boundaries, so they're instant), X jump to a
  marker (10 s before it), Y switch TV/GamePad audio, B back. Tap the bar to jump there. The TV shows the TV video
  and the GamePad its own video.
- Each recording folder gets an `info.txt` (title, tags, favorite, game, length, size, resolution, codec, markers).
  `tools/wiiu/rwu2mp4.py` copies the title, game and tags into the MP4's metadata.
