# wiiu-recorder roadmap

Working list of features and polish items, roughly in order. See `wiiu-usage.md` for what exists today.

## Next

- **Replay clips** (v0.3.0, needs hardware testing): keep the last N seconds in rolling segment files; a second hotkey saves
  them as a clip.
- **Audio**: hook the console's audio output (AX) and store it alongside video.
- **HOME Menu / Wii U Menu capture**: separate rendering path; needs care (v0.0.6 froze when hooking menus).

## Later / polish

- **Bookmarks:** pressing the clip combo during a long recording could also store a marker in the recording, so the
  converter can cut highlight clips later without extra SD writes.
- **Controller overlay polish + themes.** The v0.2.0 `--buttons` overlay works but looks rough. Make it look good,
  and let people make their own themes (e.g. a theme file with a background image, button positions/shapes and
  colors), applied by the converter. Also cover Pro Controller / Wii Remote input (KPAD), not just the GamePad.
- Browser-based converter like the 3DS project's (drag and drop a `.rwu`, nothing uploaded).
- Higher resolution / frame-rate options now that the pipeline has headroom (SD ~12–16 MB/s, one encoder per
  screen).
- Combined TV + GamePad layout option in the converter (side by side / picture in picture).
- Languages.
