# Roadmap

What's planned, roughly in order. [`wiiu-usage.md`](wiiu-usage.md) describes what exists today, and
[`wiiu-hardware-testing.md`](wiiu-hardware-testing.md) holds the measurements behind these decisions.

## Next

- Make recording in games and the HOME Menu rock solid. This comes before any new feature.
- Run a soak test of 5 to 10 minutes with Replay on, HOME Menu visits, clips, a marker, and a game exit.
- Check the Riiplay console list in [`wiiu-viewer-test-notes.md`](wiiu-viewer-test-notes.md) on real hardware.
- Test Riiplay Converter conversions on Windows and on Intel Macs.
- Build one index file for the library, so start-up reads one file instead of one per recording (about 1.2 s with
  56 recordings).
- Show game icons on library tiles, remember the sort and filter between launches, and move deleted recordings to a
  trash folder instead of removing them outright.

## Later

- **Wii U Menu capture.** Carry one recording across programs (menu, game, menu) on a single timeline, using
  plugin-shared memory, instead of separate per-program recordings.
- **Controller overlay.** The `--buttons` overlay works but looks rough. Make it look good, support themes (a file
  with a background image, button positions, shapes, and colors), and cover Pro Controller and Wii Remote input
  (KPAD) as well as the GamePad.
- **More capture options.** Higher resolution and frame rate now that the pipeline has headroom (the SD card
  sustains 12 to 16 MB/s and each screen has its own encoder). A 5.1 downmix for games that use the center and rear
  channels.
- **Converter layouts.** Side by side and picture in picture for TV plus GamePad.
- **Sharing to a phone.** A Share screen in Riiplay shows a QR code and the console's address. The console serves a
  small web page and the raw `.rwu` parts over HTTP (plain BSD sockets, LAN only, only while the screen is open,
  with a random token in the URL, `Range` support). The page decodes frames in the browser and encodes an MP4 with
  WebCodecs, so the phone saves a real video and the console only serves files. Expect it to be slow, because the
  console's network moved about 0.3 to 1.4 MB/s in tests. Phone sharing is a convenience, and copying the SD card to
  a computer stays the fast path. Safari needs version 17 or later for WebCodecs. The same page could also be hosted
  as a drag-and-drop converter.
- **Languages.**

## Done

- Replay, including overlapping clips, markers, and clip options.
- Audio from games and the HOME Menu (TV and GamePad mix), and the save combo inside the HOME Menu.
- Riiplay: library, details, player with a draggable playhead, an icon, a splash screen, and the Wii U system look.
- Riiplay Converter for Windows, macOS, and Linux.
