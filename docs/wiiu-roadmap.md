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
- **GamePad speaker audio** and **save combo inside HOME**: done in v0.6.1 (needs hardware test).
- **Soak test** (5–10 min, Replay, HOME visits, clips, marker, exit) once the above are verified.
- **On-console viewer app (optional add-on, requires the plugin):** a Wii U Menu app to browse and play recordings,
  and share them to a phone: QR code → HTTP server on the console. Since recordings are .rwu, the phone would get a
  web page that converts in the browser (like the 3DS project's converter), or the app converts on console.
