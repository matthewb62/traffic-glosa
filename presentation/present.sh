#!/bin/sh
# One click for the interview: starts the dashboard on the real boards with
# MQTT, records the run, serves these slides and opens them in the browser.
# Usage: ./present.sh /dev/cu.usbserial-A /dev/cu.usbserial-B   (junction, car)
#        ./present.sh demo                                      (fake boards)
SLIDES="$(cd "$(dirname "$0")" && pwd)"
cd "$SLIDES/.." || exit 1
if [ "$1" = "demo" ]; then
  python3 host/server.py --demo & DASH=$!
else
  J="$1"; C="$2"
  [ -z "$J" ] && { printf "Junction port: "; read -r J; }
  [ -z "$C" ] && { printf "Car port: "; read -r C; }
  python3 host/server.py --junction "$J" --car "$C" --mqtt --record demo-live.jsonl & DASH=$!
fi
python3 -m http.server 8795 --bind 127.0.0.1 --directory "$SLIDES" >/dev/null 2>&1 & WEB=$!
trap 'kill $DASH $WEB 2>/dev/null' EXIT INT TERM
sleep 3
open "http://127.0.0.1:8795/index.html?dash=http://localhost:8000/"
echo "Running. Press Ctrl+C here to stop the dashboard and the slides."
wait $DASH
