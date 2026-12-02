#!/bin/sh
# Updates a board over WiFi: ./ota.sh <board address> [build dir]
# The build dir defaults to build/ (use build_v4 for the v4 board).
# The board must already run firmware with the update server (POST /update).
set -e
[ -n "$1" ] || { echo "Usage: $0 <board address> [build dir]" >&2; exit 1; }
HOST="$1"
BIN="$(dirname "$0")/${2:-build}/julelys.bin"
[ -f "$BIN" ] || { echo "No $BIN - run idf.py build first" >&2; exit 1; }
echo "Uploading $BIN"
echo "Before: $(curl -fsS --max-time 5 "http://$HOST/info")"
curl -fsS --max-time 120 --data-binary @"$BIN" -H "Content-Type: application/octet-stream" "http://$HOST/update"
echo "Waiting for the board to come back..."
for i in $(seq 1 60); do
  sleep 2
  if INFO=$(curl -fsS --max-time 2 "http://$HOST/info" 2>/dev/null); then
    echo "After:  $INFO"
    exit 0
  fi
done
echo "The board did not come back within 2 minutes; it rolls back to the old firmware if the new one has no network" >&2
exit 1
