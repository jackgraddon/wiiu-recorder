# wiiu-recorder Viewer — design draft

An optional Wii U Menu app that works with the plugin (it reads the plugin's recordings; the plugin never needs it).
Goals, from the user: browse and play recordings on the console, and share them to a phone over the local network
(QR code → HTTP on the console, "slow but convenient", like the Switch's album sharing). People who want speed copy
`sd:/wiiu-recorder/` to a computer and use `tools/wiiu/rwu2mp4.py`.

## What it works with

- Recordings: `sd:/wiiu-recorder/<title id>-<time>/part-NNNN.rwu` (manual recordings) and `…-replayN/` (clips).
  Each part is a self-contained `.rwu` (v3 header; FRAM q565 frames for stream 0 TV / 1 GamePad; AUDI 48 or 32 kHz
  stereo s16be per stream; MARK markers). Older single-file `.rwu` recordings too.
- Frames are q565 (lossless, per-frame) at 640×360 (TV) / 426×240 (GamePad), 10–20 fps. Decoding one frame is
  cheap on the Wii U CPU (the plugin encodes at ~10 ms/frame; decode is simpler).

## App structure

- Format: `.wuhb` (Aroma's bundle format: icon, name, assets), built with wut + `wuhbtool` (already installed).
- UI and playback: **SDL2 for Wii U** (`wiiu-sdl2`, `wiiu-sdl2_ttf`, `wiiu-sdl2_image` from devkitPro; needs one
  `sudo dkp-pacman -S` on the build machine). SDL gives TV + GamePad rendering, input, and audio output.
- Shared code: the `.rwu` parser and q565 decoder are the same C used by `tools/wiiu/rwu2raw.c`
  (`codec/source/codec.c`), moved into a small library both use.

### Screens

1. **Library**: grid of recordings and clips, newest first, grouped by game (title ID → name/icon via the
   console's title metadata). Each tile: thumbnail (first TV frame, decoded on demand and cached), length, size,
   "clip" badge. Delete (with confirmation) and rename from here.
2. **Player**: TV video on the TV, GamePad video on the GamePad (or TV video on both if the GamePad stream is
   absent), each with its own audio track per the plugin's rules. Play/pause, seek by part (5 s granularity, exact
   seek within a part), marker list to jump to markers, frame step.
3. **Share**: a QR code for `http://<console IP>:<port>/` plus the address as text, and a list of active
   downloads.

## Sharing to a phone

A phone can't play `.rwu`, and the console has no usable H.264 encoder. Options:

| Option | How | Pros | Cons |
|---|---|---|---|
| **A. Browser converts (recommended)** | The console serves a small web page plus the raw `.rwu` parts. The page (JavaScript, same decoder ported, or WebAssembly) decodes frames and encodes MP4 with the browser's **WebCodecs** H.264 encoder + a small MP4 muxer, then offers "Save video". | Real MP4 that phones save to the gallery; console only serves files (cheap, simple). Same page could later be hosted publicly as a drag-and-drop converter (like the 3DS project's). | Needs a modern browser (WebCodecs: Chrome/Android, Safari 17+ on iOS). Conversion uses the phone's battery for a minute. Transfer is the raw size (~3–6 MB/s worth of data per recorded second). |
| B. Console converts to MJPEG AVI | App encodes JPEG frames (libjpeg portlib) + PCM into AVI. | No phone-side work. | iOS Photos doesn't play MJPEG AVI; slow on console; big files. |
| C. View-only streaming | Page decodes and plays in a `<canvas>` without saving. | Simplest page. | Can't save to gallery. |

Plan: **A**, with C falling out of it for free (preview before converting).

### HTTP server

- Plain BSD sockets (wut), one listening thread, a few connection threads; routes:
  `GET /` (page), `GET /api/list` (JSON of recordings), `GET /rec/<dir>/part-NNNN.rwu` (file, supports `Range`).
- Throughput is limited by the console's network stack (FTP managed ~0.3–1.4 MB/s in our tests), so a 30 s clip
  (~100–160 MB at lossless/both screens) could take a few minutes. Mitigations: download only the TV stream (server
  strips GamePad records on the fly), or offer a smaller "lossy/half-res" re-encode on the console first.
- QR code: `qrcodegen` (MIT, single C file) rendered as an SDL texture.
- Security: LAN only, only while the Share screen is open, random path token in the URL.

## Decisions (user, 2026-11-30)

1. **Transfer size:** serve the recording as is, even if it is slow. Phone sharing is a convenience, not the fast
   path (that is copying the SD card to a computer). No on-console re-encode.
2. **Thumbnails:** the app makes them. It scans for new recordings, decodes the first TV frame and caches it
   (e.g. `sd:/wiiu-recorder/.viewer/thumbs/<folder>.bin`). The plugin stays unaware of the app.
3. **Title names/icons:** read them from the console's title metadata (meta.xml / iconTex.tga via the title's
   path), falling back to the title ID.
4. **Folders being written:** the app skips `.work/` and any folder whose last part has no END! record yet.
