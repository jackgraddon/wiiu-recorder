# Using wiiu-recorder (v0.1.5)

1. Copy `wiiu-recorder.wps` to `sd:/wiiu/environments/aroma/plugins/` and reboot.
2. In any game, press **MINUS + right stick click** to start recording. An on-screen notification confirms each
   start, stop (with length and size) and error, and the GamePad buzzes too (once on start, twice on stop, long on
   an error). The first recording after launching a game shows "preparing SD card..." for a few seconds; presses
   during that time are ignored.
3. Press the combo again to stop. Recordings also stop automatically after the configured length, before a file
   reaches the FAT32 size limit, or when you close the game (the file is finished first).
4. Recordings are saved to `sd:/wiiu-recorder/<title id>-<time>.rwu`. Convert one on a PC (needs `cc` and
   `ffmpeg`):

   ```sh
   python3 tools/wiiu/rwu2mp4.py 0005000010106100-XXXXXXXX.rwu
   ```

   A recording of both screens produces `...-tv.mp4` and `...-gamepad.mp4`.

## Settings (WUPS menu: L + DPAD-DOWN + MINUS → wiiu-recorder)

| Setting | Options | Default |
|---|---|---|
| Recorder enabled | on / off | on |
| Screens | TV / GamePad / TV + GamePad | TV + GamePad |
| GamePad frame rate | Same as TV / Half | Same as TV |
| Start / stop recording | any button combo | MINUS + right stick click |
| Frame rate | 10 / 15 / 20 fps | 15 fps |
| Quality | Lossless / Smaller (slightly lossy) | Lossless |
| Stop recording after | 5 / 10 / 15 min | 10 min |
| Run SD speed test before next recording | turn on; runs once (~30 s), result shown on screen | off |
| Reset all settings to defaults | turn on, then close the menu | off |

## Current limits

- No audio yet.
- If the SD card falls behind while recording both screens, GamePad frames are skipped first so the TV stays
  smooth. Choosing "Half" for the GamePad frame rate makes this much less likely.
- Games only: not the Wii U Menu, HOME Menu overlay, or system apps.
- Output is downscaled to at most 640 wide (720p → 640×360, 1080p → 640×360, GamePad 854×480 → 426×240).
- Needs game memory for the first recording in a session: ~11 MB for the TV, ~3.3 MB more for the GamePad. If a
  screen can't be set up, a notification says so and the other screen is still recorded.
- Source formats supported: R10G10B10A2, RGBA8 and sRGB RGBA8 TV buffers without MSAA.
