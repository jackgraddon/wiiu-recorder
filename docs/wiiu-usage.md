# Using wiiu-recorder (v0.1.1)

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

## Settings (WUPS menu: L + DPAD-DOWN + MINUS → wiiu-recorder)

| Setting | Options | Default |
|---|---|---|
| Recorder enabled | on / off | on |
| Start / stop recording | any button combo | MINUS + right stick click |
| Frame rate | 10 / 15 / 20 fps | 15 fps |
| Quality | Lossless / Smaller (slightly lossy) | Lossless |
| Stop recording after | 5 / 10 / 15 min | 10 min |
| Reset all settings to defaults | turn on, then close the menu | off |

## Current limits

- TV image only, no GamePad screen and no audio yet.
- Games only: not the Wii U Menu, HOME Menu overlay, or system apps.
- Output is downscaled to at most 640 wide (720p → 640×360, 1080p → 640×360, 480p → 427×240).
- Needs ~11–12 MB of the game's memory for the first recording in a session; if a game doesn't have it, the
  GamePad gives a long rumble and nothing is recorded.
- Source formats supported: R10G10B10A2, RGBA8 and sRGB RGBA8 TV buffers without MSAA.
