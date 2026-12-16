#!/bin/sh
# Re-export glosa-slides.pdf from index.html (run after pasting new evidence).
# Serves this folder for a moment, because Chrome blocks the video and images from file://.
cd "$(dirname "$0")"
python3 -m http.server 8795 --bind 127.0.0.1 >/dev/null 2>&1 &
SERVER=$!
sleep 1
"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" --headless=new --disable-gpu \
  --no-pdf-header-footer --virtual-time-budget=4000 \
  --print-to-pdf="$PWD/glosa-slides.pdf" "http://127.0.0.1:8795/index.html" 2>/dev/null
kill $SERVER
echo "wrote $PWD/glosa-slides.pdf"
