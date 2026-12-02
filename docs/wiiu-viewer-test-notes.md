# Viewer: to check on the console

Changes made without console access (previewed only on the Mac, whose renderer and font differ). Tick these off on
real hardware, newest first.

## Glossy button prompts (2026-12-02)

- [ ] Footer prompts (library, player, dialogs, keyboard) show glossy gray button images (A, B, X, Y, L, R, ZL, ZR, plus, minus) instead of flat discs.
- [ ] The letters are readable at arm's length on the GamePad, in both light and dark themes.
- [ ] L and R (and ZL and ZR) sit close together in the player footer with no gap or overlap.
- [ ] Tapping a prompt still presses in and triggers its button, and the TV still shows none.

## System-app restyle (2026-12-01)

Look and feel
- [ ] Page background: faint rounded squares are visible but subtle on both screens (not banded or blotchy).
- [ ] Background squares slowly brighten and fade, each on its own cycle: subtle, smooth, no flicker, and the frame rate holds (watch the "library frame 120" timing in the log; it was ~3 s).
- [ ] Side column (GamePad): rounded top-right/bottom-right corners, soft shadow to its right, thin dividers.
- [ ] Side column icons: the new filled icons (generated from `assets/icons/*.svg`) look crisp at 50 px, with a soft
      drop shadow; the selected one is red.
- [ ] Close block at the bottom of the column: dark grey with a big grey X and "Close".
- [ ] Footer runs behind the column: no seam or border where the Close block meets the white prompt strip.
- [ ] Selected column item looks pressed in (recessed grey well, shadow at the top, light edge at the bottom).
- [ ] Header bar: glossy red, title with a soft shadow, divider lines, "Newest ▾" tab.
- [ ] Section band ("All Recordings" etc.): rounded, faded checker on the right, count and free space on the right.
- [ ] List rows: framed pictures (white border, shadow), bold dark titles, grey pill for length/markers, dashed
      dividers. The selected row has a red outline and a white fill.
- [ ] Titles drawn "bold" (the same text twice, 1 px apart): crisp on the TV and GamePad, not smeared. If smeared,
      drop `text_bold` back to `text` in `ui.c`.
- [ ] Button prompts: dark grey discs with white letters, readable on the white footer.
- [ ] TV: bar + band with the selected title, white panel with framed picture and dashed info rows, "Up next" row.
- [ ] TV shows no tap or button indicators: no "Newest ▾" tab, no prompts in dialogs or on the player bar.
- [ ] TV "Up next": pictures with a one-line title under each, long titles end in "...", nothing cut off at the bottom of the screen.
- [ ] Dialogs: dim + white panel with a red title strip. List dialogs (Options, Sort & Filter) have dashed rows and
      the prompts inside the panel; Delete asks with two wide buttons side by side (Cancel / Delete).
- [ ] Player bar: light strip, grey track with red fill and a white knob, prompts readable.
- [ ] Loading screen: bar + white panel "Looking for new recordings" with a rounded progress bar.
- [ ] Dark theme (Settings > Theme): still readable everywhere (the restyle was tuned for light).

Behaviour
- [ ] Close (tap the bottom of the column): returns to the Wii U Menu cleanly (uses `SYSLaunchMenu()`; the log should
      show "close button", then a normal exit).
- [ ] Column has four places only (Library / Clips / Favorites / Settings); tapping one switches view. Minus (or tapping the "Select" prompt) enters select mode.
- [ ] Tapping the "Newest ▾" tab in the header opens Sort & Filter.
- [ ] Tapping a row selects it, again plays it; dragging scrolls by a row; four rows of two are visible.
- [ ] D-pad: Left from the first column moves to the side column; Up/Down there; Right/A back to the list.
- [ ] X on a recording: the Options dialog only (no separate details panel behind it).
- [ ] Delete dialog: Left/Right moves between Cancel and Delete; tapping either works; tapping outside cancels.
- [ ] Player: tapping the bar seeks (the bar's tap area moved with its new 108 px height).
- [ ] Start-up time unchanged (icons are embedded PNGs; nothing new is read from the SD card).

## Smooth shapes and motion (2026-12-01)
- [ ] Circles and rounded corners are smooth (drawn from one anti-aliased disc texture), with no seams or gaps at corners.
- [ ] Library fps (log line "library: 300 frames") at or above the 50 fps measured before this change.
- [ ] Dialogs rise ~36 px into place as the dim fades in (~0.2 s); tapping during the rise still picks the right row.
- [ ] Tapped footer prompts (Play, Options, ...) show a pressed-in pill for a moment.
- [ ] Switching Library / Clips / Favorites / Settings fades quickly from white on both screens.

## Riiplay name, icon and splash (2026-12-01)
- [ ] Wii U Menu shows the app as "Riiplay" with the red TV icon (the Menu may need a restart to refresh its icon cache).
- [ ] The start-up wait shows the Riiplay splash on the TV and GamePad instead of a grey screen.
- [ ] Header reads "Riiplay"; Settings > About says "Riiplay".
