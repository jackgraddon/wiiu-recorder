# wiiu-recorder roadmap

Working list of features and polish items, roughly in order. See `wiiu-usage.md` for what exists today.

## Next

- **Replay clips**: done (v0.3.0–v0.3.6), including overlapping clips, markers and clip options.
- **Audio**: done (v0.4.2–v0.4.3): TV mix front L/R, in sync (user-verified). Later: GamePad speaker, 5.1 downmix for
  games that use the center/rear channels.
- **HOME Menu capture**: done (v0.5.2–v0.5.9): video on both screens and audio (TV + GamePad mix), always on.
- **Make in-game + HOME capture rock solid** before anything else (user priority, 2026-11-30).
- **Wii U Menu capture (later, optional):** carry one recording across programs (menu → game → menu) on a single
  timeline, using plugin-shared memory, rather than separate per-program recordings.

## Later / polish

- **Controller overlay polish + themes.** The v0.2.0 `--buttons` overlay works but looks rough. Make it look good,
  and let people make their own themes (e.g. a theme file with a background image, button positions/shapes and
  colors), applied by the converter. Also cover Pro Controller / Wii Remote input (KPAD), not just the GamePad.
- Browser-based converter like the 3DS project's (drag and drop a `.rwu`, nothing uploaded).
- Higher resolution / frame-rate options now that the pipeline has headroom (SD ~12–16 MB/s, one encoder per
  screen).
- Combined TV + GamePad layout option in the converter (side by side / picture in picture).
- Languages.
- **GamePad speaker audio in games**: mix the game's DRC final mix into recordings (same technique as HOME audio).
- **Save combo inside HOME**: currently ignored (handled on the paused game's thread); queue it or handle it in HOME.
- **vWii (sidebar, separate project):** Wii mode runs without Cafe OS/Aroma, so this plugin cannot follow. A Wii-side
  loader patch could hook the game's XFB hand-off (640×480 YUV) and write .rwu-style files; slower hardware, per-game
  patching. An HDMI capture card is the easy alternative.
