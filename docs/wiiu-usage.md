# Using wiiu-recorder (v0.1.0)

1. Copy `wiiu-recorder.wps` to `sd:/wiiu/environments/aroma/plugins/` and reboot.
2. In any game, press **MINUS + right stick click** to start recording. The GamePad rumbles once when recording
   starts (the very first recording after launching a game can take a few seconds while the SD card warms up),
   twice when it stops, and once long if something went wrong.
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

## Current limits

- TV image only, no GamePad screen and no audio yet.
- Games only: not the Wii U Menu, HOME Menu overlay, or system apps.
- Output is downscaled to at most 640 wide (720p → 640×360, 1080p → 640×360, 480p → 427×240).
- Needs ~11–12 MB of the game's memory for the first recording in a session; if a game doesn't have it, the
  GamePad gives a long rumble and nothing is recorded.
- Source formats supported: R10G10B10A2, RGBA8 and sRGB RGBA8 TV buffers without MSAA.
