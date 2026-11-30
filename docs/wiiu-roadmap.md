# wiiu-recorder roadmap

Working list of features and polish items, roughly in order. See `wiiu-usage.md` for what exists today.

## Next

- **Replay clips**: done (v0.3.0–v0.3.6), including overlapping clips, markers and clip options.
- **Audio**: done (v0.4.2–v0.4.3): TV mix front L/R, in sync (user-verified). Later: GamePad speaker, 5.1 downmix for
  games that use the center/rear channels.
- **HOME Menu / Wii U Menu capture**: separate rendering path; needs care (v0.0.6 froze when hooking menus).

## Later / polish

- **Controller overlay polish + themes.** The v0.2.0 `--buttons` overlay works but looks rough. Make it look good,
  and let people make their own themes (e.g. a theme file with a background image, button positions/shapes and
  colors), applied by the converter. Also cover Pro Controller / Wii Remote input (KPAD), not just the GamePad.
- Browser-based converter like the 3DS project's (drag and drop a `.rwu`, nothing uploaded).
- Higher resolution / frame-rate options now that the pipeline has headroom (SD ~12–16 MB/s, one encoder per
  screen).
- Combined TV + GamePad layout option in the converter (side by side / picture in picture).
- Languages.
