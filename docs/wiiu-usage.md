# Using Riiplay and the Capture Plugin

## Get started

1. Extract `wiiu-recorder-sd.zip` to the root of the SD card and reboot. If you copy files by hand, the plugin goes in `sd:/wiiu/environments/aroma/plugins/` and the app in `sd:/wiiu/apps/`.
2. In any game, press <img src="assets/buttons/r.svg" height="20" align="absmiddle" alt="R"> + <img src="assets/buttons/r-stick.svg" height="20" align="absmiddle" alt="right stick click"> to start recording. An on-screen notification confirms every start, stop (with length and size), and error. The GamePad buzzes too, once on start, twice on stop, and long on an error. The first recording after a game launches shows "preparing SD card..." for a few seconds, and presses during that time are ignored.
3. Press the combo again to stop. Recordings also stop on their own after the configured length, just before a file reaches the FAT32 size limit, and when you close the game (the file is finished first).
4. Recordings are folders: `sd:/wiiu-recorder/<title id>-<time>/part-0001.rwu, part-0002.rwu, ...`. Each part is 5 seconds. Convert them with the [Riiplay Converter](#riiplay-converter-desktop-app), or from a checkout (needs `cc` and `ffmpeg`):

   ```sh
   python3 tools/wiiu/rwu2mp4.py 0005000010106100-XXXXXXXX
   ```

   Older single `.rwu` files convert the same way. A recording of both screens produces `...-tv.mp4` and `...-gamepad.mp4`. Add `--buttons` to draw the recorded GamePad buttons and sticks in the corner of the TV video.

The GamePad and Pro Controller use the combos above. Wii Remotes have no stick to click, so they hold a combo for 1 second instead, and the remote that pressed it gets the rumble.

## Riiplay Converter (desktop app)

A small app that converts recordings to MP4 on Windows (x64), macOS (Apple silicon and Intel), and Linux (x86_64 and arm64). ffmpeg is inside. Download it from the [latest release](https://github.com/jackgraddon/wiiu-recorder/releases/latest).

- Windows: unzip `riiplay-converter-windows-x64.zip` anywhere and run `riiplay-converter\riiplay-converter.exe`. The app isn't signed, so SmartScreen may say "Windows protected your PC". Click **More info**, then **Run anyway**.
- macOS: unzip `riiplay-converter-macos-arm64.zip` (Intel Macs use `riiplay-converter-macos-x64.zip`) and move **Riiplay Converter** to Applications. It isn't notarized, so the first time, right-click it and choose **Open**, then **Open** again. Or run `xattr -dr com.apple.quarantine "/Applications/Riiplay Converter.app"`.
- Linux: run `tar xzf riiplay-converter-linux-x64.tar.gz` (or `-arm64`), then `riiplay-converter/riiplay-converter`. You need glibc 2.35 or newer, which covers Ubuntu 22.04, Debian 12, and Fedora 36 on up.

Then:

1. Click **Open Folder…** and pick a recording folder, the `wiiu-recorder` folder on the SD card, or the card itself. **Open .rwu File…** handles older single-file recordings. On a Mac you can also drop any of these on the app's icon.
2. Pick recordings in the list (shift, cmd, or ctrl-click for several). Each row shows the game, title, length, and screens.
3. Choose your options. **TV** and **GamePad** give one MP4 each. **Show GamePad buttons on the TV video** is `--buttons`. **Also cut a clip at each marker** takes the number of seconds before the marker (`--markers=N`), and markers added in Riiplay count. MP4s land next to each recording unless **Save To…** says otherwise.
4. Click **Convert**. The bar shows progress for each recording, and the log shows what was written. **Show MP4s** opens the folder.

The MP4s match what `rwu2mp4.py` makes: H.264 (CRF 18) with AAC sound, plus the title, game, and tags from Riiplay in the metadata. Converting straight from the SD card works but is slow. Copy the folders to the computer first.

`riiplay-converter --convert FOLDER [--buttons] [--markers=N]` converts without the window. On Linux that's the command as written. On a Mac the binary is `Riiplay Converter.app/Contents/MacOS/riiplay-converter`. On Windows it's `riiplay-converter.exe`, which prints nothing because it's a window app, so check for the MP4s. To build it yourself, run `tools/wiiu/converter/build.sh` on macOS, Linux, or Windows in an MSYS2 UCRT64 shell (you need Python 3 with Tk, `cc`, `nasm`, `git`, and `curl`). For Linux from any machine, run `docker buildx build -f tools/wiiu/converter/Dockerfile -o out .`. The release workflow builds and attaches both.

## Replay

Set **Replay** to anything from 15 s to 2 min. About 15 s after a game starts, the plugin begins capturing into `sd:/wiiu-recorder/.work/`. It keeps only the last Replay length (plus up to one 5 s part). Press <img src="assets/buttons/l.svg" height="20" align="absmiddle" alt="L"> + <img src="assets/buttons/r-stick.svg" height="20" align="absmiddle" alt="right stick click"> to save it as a clip folder ending in `-replayN`. "Saving clip..." appears at once and turns into "clip saved: last 0:30" when it's done.

Every press makes its own clip, though presses within 1.5 s count as one. Each clip ends at the moment you pressed. Saving is instant unless the footage overlaps an earlier clip or a running recording. Those parts are copied in the background, so the confirmation takes a little longer.

- The save combo also works while the HOME Menu is open. The clip is confirmed when you return to the game.
- You can still press the record combo during Replay. That recording is kept as its own folder, and Replay carries on.
- **Save while recording** is a setting with three choices: *Save a clip*, *Add a marker*, and *Clip + marker* (the default). With Replay off, the save combo always adds a marker during a recording. Markers cost nothing on the console. Convert with `--markers` (or `--markers=20` for 20 s) to cut a clip ending 2 s after each marker.
- **Clip overlap** lets a clip overlap the previous one when set to *Allow* (the overlap is copied). *Start after last clip* begins each clip where the last one ended, so nothing is copied.
- A clip always covers the full Replay length, even when part of it sits in an earlier clip or a running recording. Those parts are copied, and only then does saving cause extra SD writes (up to about 150 MB for 30 s of both screens). Everything else moves instantly.
- Replay writes to the SD card the whole time it's on, about 5 MB/s for both screens at 15 fps (roughly 18 GB an hour). That's why it's off by default. A "Half" GamePad rate or TV-only recording cuts it.
- Replay needs the plugin's game memory (about 15 MB) from 15 s after launch, not just when you record.

## Settings

Open the plugin menu with <img src="assets/buttons/l.svg" height="20" align="absmiddle" alt="L"> + <img src="assets/buttons/dpad-down.svg" height="20" align="absmiddle" alt="D-pad Down"> + <img src="assets/buttons/minus.svg" height="20" align="absmiddle" alt="Minus"> and pick Capture Plugin. Menu names are short, so this table says what each one does.

| Setting | What it does | Options | Default |
|---|---|---|---|
| Enabled | Turns the recorder on or off | on / off | on |
| Record | Start / stop a recording | any button combo | <img src="assets/buttons/r.svg" height="20" align="absmiddle" alt="R"> + <img src="assets/buttons/r-stick.svg" height="20" align="absmiddle" alt="right stick click"> |
| Replay buffer | Always records the last N seconds so a clip can be saved after the fact | Off / 15 s / 30 s / 1 min / 2 min | Off |
| Save clip | Saves the Replay buffer as a clip | any button combo | <img src="assets/buttons/l.svg" height="20" align="absmiddle" alt="L"> + <img src="assets/buttons/r-stick.svg" height="20" align="absmiddle" alt="right stick click"> |
| Wiimote record (hold) | Wii Remote start / stop, held 1 s | any combo | <img src="assets/buttons/one.svg" height="20" align="absmiddle" alt="1"> + <img src="assets/buttons/two.svg" height="20" align="absmiddle" alt="2"> + <img src="assets/buttons/dpad-down.svg" height="20" align="absmiddle" alt="D-pad Down"> |
| Wiimote save clip (hold) | Wii Remote save clip, held 1 s | any combo | <img src="assets/buttons/one.svg" height="20" align="absmiddle" alt="1"> + <img src="assets/buttons/two.svg" height="20" align="absmiddle" alt="2"> |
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
| TVii icon opens Riiplay | Shows the Nintendo TVii icon on the Wii U Menu and makes it open Riiplay. Takes effect the next time the Wii U Menu starts. Tested only on firmware 5.5.2 USA, so use it at your own risk (see below) | on / off | off |
| Speed test | Diagnostic: turns off parts of the capture pipeline; resets on reboot | Off / Copy only / Copy + scale / Old copy / Ctx switch / No texture / 8-bit | Off |
| SD speed test | Runs once before the next recording (~30 s), result shown on screen | turn on | off |
| Reset settings | Resets everything to defaults when the menu closes | turn on | off |

## About the SD card

- The first 20 MB or so written in a session go slowly on the cards tested. The first recording after a game starts warms the card up by writing and deleting a 20 MB scratch file. Turn on "Pre-warm SD" to do that in the background instead. The wear is negligible, and recording itself writes 200 to 250 MB a minute for both screens, like any video recorder.
- Use a decent card with free space. If the console loses power mid-recording, the file is cut short, but the frames before that still convert.

## Limits

- Audio is 48 kHz 16-bit stereo. The TV video gets the TV sound, and the GamePad video gets the GamePad speaker. In the HOME Menu, where navigation sounds play on the GamePad, they're mixed into the TV audio too. Converted MP4s get an AAC track automatically.
- The button overlay covers the GamePad only. Pro Controllers and Wii Remotes aren't drawn.
- If the SD card falls behind while recording both screens, GamePad frames are skipped first so the TV stays smooth. Choosing "Half" for the GamePad frame rate makes that much less likely.
- Games work, and so does the HOME Menu while a recording or Replay is running (always on, with its audio, experimental). The Wii U Menu and system apps don't.
- Output is downscaled to at most 640 wide. Both 720p and 1080p become 640x360, and the GamePad's 854x480 becomes 426x240.
- The first recording in a session needs game memory, about 11 MB for the TV and 3.3 MB more for the GamePad. If a screen can't be set up, a notification says so, and the other screen is still recorded.
- Supported source formats are R10G10B10A2, RGBA8, and sRGB RGBA8 TV buffers without MSAA.

## Riiplay

Riiplay (`wiiu-recorder-viewer.wuhb` in `sd:/wiiu/apps/`) is the library. It shows up on the Wii U Menu as Riiplay, with light and dark themes.

- On first launch, "Looking for new recordings" reads each recording it hasn't seen before: thumbnail, length, size, and markers. It saves that in the recording's `info.txt`, so later launches only process new ones. The bar and time estimate cover just those.
- The GamePad shows the grid. Touch a recording to select it, touch it again to play, drag to scroll, and tap the button hints at the bottom. The TV shows the selected recording in detail.
- Library: <img src="assets/buttons/a.svg" height="20" align="absmiddle" alt="A"> plays, <img src="assets/buttons/x.svg" height="20" align="absmiddle" alt="X"> opens details, <img src="assets/buttons/y.svg" height="20" align="absmiddle" alt="Y"> favorites, <img src="assets/buttons/plus.svg" height="20" align="absmiddle" alt="Plus"> sorts and filters, and <img src="assets/buttons/minus.svg" height="20" align="absmiddle" alt="Minus"> starts selecting (then <img src="assets/buttons/a.svg" height="20" align="absmiddle" alt="A"> picks recordings and <img src="assets/buttons/x.svg" height="20" align="absmiddle" alt="X"> offers actions on the selection: tag, favorite, and delete). The header shows the sort or filter and the free SD space.
- Details (<img src="assets/buttons/x.svg" height="20" align="absmiddle" alt="X">): play, edit the title, edit tags, favorite, or delete. Delete asks first and frees the space at once. Titles and tags are typed on the Wii U's own keyboard.
- Player: <img src="assets/buttons/a.svg" height="20" align="absmiddle" alt="A"> pauses, <img src="assets/buttons/l.svg" height="20" align="absmiddle" alt="L">/<img src="assets/buttons/r.svg" height="20" align="absmiddle" alt="R"> jump 5 s, and <img src="assets/buttons/zl.svg" height="20" align="absmiddle" alt="ZL">/<img src="assets/buttons/zr.svg" height="20" align="absmiddle" alt="ZR"> jump 30 s. Jumps land on 5-second boundaries, so they're instant. <img src="assets/buttons/x.svg" height="20" align="absmiddle" alt="X"> jumps to a marker (10 s before it), <img src="assets/buttons/y.svg" height="20" align="absmiddle" alt="Y"> switches between TV and GamePad audio, and <img src="assets/buttons/b.svg" height="20" align="absmiddle" alt="B"> goes back. Drag the playhead or tap the bar to seek. The TV plays the TV video, and the GamePad plays its own.
- Each recording folder gets an `info.txt` with the title, tags, favorite, game, length, size, resolution, codec, and markers. `tools/wiiu/rwu2mp4.py` copies the title, game, and tags into the MP4's metadata.

## TVii icon opens Riiplay (experimental)

Turn on **TVii icon opens Riiplay** and the plugin brings the Nintendo TVii icon back to the Wii U Menu. Tapping it opens Riiplay instead of the discontinued TVii.

- Everything happens in memory while the Wii U Menu runs. Nothing on the console's system storage changes. Turn the setting off and restart the Menu to put it all back.
- The plugin changes one instruction in the Wii U Menu, found by its exact bytes. If your Menu version doesn't match, the plugin leaves it alone, and the debug log says `check function at 00000000 (hits=0)`.
- Only firmware 5.5.2 USA is tested. Other versions or regions may not show the icon, and in the worst case could freeze the Wii U Menu at start-up. If that happens, turn the setting off from the plugin menu, or delete `wiiu-recorder.wps` from the SD card on a computer.
- Opened this way, Riiplay skips its splash screen.
