#!/bin/bash
# Renders the button glyphs (docs/assets/buttons/*.svg) to assets/buttons/btn_NAME.png at 4x with headless Chrome
# (the SVGs use text and gradients, which SDL2_image's SVG loader can't draw). Then run: make icons
set -e
cd "$(dirname "$0")/.."
CHROME=${CHROME:-"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"}
TMP=$(mktemp -d)
for n in a b x y l r zl zr plus minus; do
  svg=../../docs/assets/buttons/$n.svg
  w=$(sed -n 's/.* width="\([0-9]*\)" height.*/\1/p' "$svg" | head -1)
  echo "<body style='margin:0;background:transparent'><img src='file://$PWD/$svg' width='$((w*4))' height='128'></body>" > "$TMP/$n.html"
  out=assets/buttons/btn_$n.png
  rm -f "$out"
  "$CHROME" --headless --no-sandbox --disable-gpu --hide-scrollbars --virtual-time-budget=3000 --default-background-color=00000000 \
    --user-data-dir="$TMP/prof" --window-size=$((w*4)),400 --screenshot="$PWD/$out" "file://$TMP/$n.html" >/dev/null 2>&1 &
  pid=$!
  for i in $(seq 1 60); do [ -s "$out" ] && break; sleep 0.5; done
  sleep 0.5; kill $pid 2>/dev/null || true; wait $pid 2>/dev/null || true
  [ -s "$out" ] || { echo "failed: $n"; exit 1; }
  echo "$out"
done
rm -rf "$TMP"
