# Using wiiu-recorder (v0.6.1)

1. Copy `wiiu-recorder.wps` to `sd:/wiiu/environments/aroma/plugins/` and reboot.
2. In any game, press **R + right stick click** to start recording. An on-screen notification confirms each
   start, stop (with length and size) and error, and the GamePad buzzes too (once on start, twice on stop, long on
   an error). The first recording after launching a game shows "preparing SD card..." for a few seconds; presses
   during that time are ignored.
3. Press the combo again to stop. Recordings also stop automatically after the configured length, before a file
   reaches the FAT32 size limit, or when you close the game (the file is finished first).
4. Recordings are saved as folders: `sd:/wiiu-recorder/<title id>-<time>/part-0001.rwu, part-0002.rwu, ...`
   (5-second parts). Convert a folder on a PC (needs `cc` and `ffmpeg`):

   ```sh
   python3 tools/wiiu/rwu2mp4.py 0005000010106100-XXXXXXXX
   ```

   Older single `.rwu` files still convert the same way.

## Replay

Set **Replay** to 15 s – 2 min. About 15 s after a game starts, the recorder begins capturing continuously into
`sd:/wiiu-recorder/.work/` and keeps only the last Replay length (plus up to one 5 s part). Press **L + right stick click** to save it as a clip folder ending in `-replayN`. "Saving clip..." appears immediately and turns into
"clip saved: last 0:30" when it is done. Every press is its own clip (presses within 1.5 s count as one), and each
clip ends at the moment you pressed. Saving is instant unless footage overlaps an earlier clip or a running
recording; that part is copied in the background, so the clip takes a little longer to confirm.

- The save combo also works while the HOME Menu is open (the clip is confirmed when you return to the game).
- You can still press the record combo during Replay; that recording is kept as its own folder and Replay carries on.
- **Save combo during a recording** (setting): *Save a clip*, *Add a marker*, or *Clip + marker* (default). With
  Replay off, the save combo always adds a marker during a recording. Markers cost nothing on the console; convert
  with `--markers` (or `--markers=20` for 20 s) to also cut a clip ending 2 s after each marker.
- **Clips after a clip** (setting): *Full length* lets a clip overlap the previous one (the overlap is copied);
  *Start after previous clip* begins each clip where the last one ended, so nothing is ever copied.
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

| Setting | Options | Default |
|---|---|---|
| Recorder enabled | on / off | on |
| Replay: keep the last | Off / 15 s / 30 s / 1 min / 2 min | Off |
| Save Replay clip | any button combo | L + right stick click |
| Wii Remote: start / stop recording | any combo, held 1 s | hold 1 + 2 + D-pad Down |
| Wii Remote: save Replay clip | any combo, held 1 s | hold 1 + 2 |
| Clips after a clip | Full length (may overlap) / Start after previous clip | Full length |
| Save combo while recording | Save a clip / Add a marker / Clip + marker | Clip + marker |
| Screens | TV / GamePad / TV + GamePad | TV + GamePad |
| GamePad frame rate | Same as TV / Half | Half |
| Record GamePad button presses | on / off (stored with each frame; drawn only if you convert with `--buttons`) | on |
| Prepare SD card when a game starts | on / off: does the ~10 s / 20 MB SD warm-up in the background ~15 s after a game starts, so the first recording starts instantly | off |
| Start / stop recording | any button combo | R + right stick click |
| Frame rate | 10 / 15 / 20 fps | 15 fps |
| Quality | Lossless / Smaller (slightly lossy) | Lossless |
| Stop recording after | 5 / 10 / 15 min | 10 min |
| Save debug log to SD card | on / off: writes `sd:/wiiu-recorder/wiiu-recorder.log` (useful for bug reports) | off |
| Run SD speed test before next recording | turn on; runs once (~30 s), result shown on screen | off |
| Reset all settings to defaults | turn on, then close the menu | off |

## About the SD card

- The first ~20 MB written in a session go slowly on the cards tested, so the first recording after a game starts
  warms the card up by writing and deleting a 20 MB scratch file (or turn on "Prepare SD card when a game starts").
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
