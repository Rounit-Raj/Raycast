#!/usr/bin/env bash
# Usage: hypr-cpu.sh base|enc   (needs NAME=<HEADLESS-n> in the environment)
set -euo pipefail
MODE=${1:?mode: base|enc}
: "${NAME:?set NAME to the current HEADLESS-n}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT=/tmp/hypr-top-$MODE.txt

top -b -n 7 -d 5 -p "$(pgrep -x Hyprland)" | grep Hyprland > "$OUT" &
TOPJOB=$!
sleep 5
if [ "$MODE" = enc ]; then
  "$ROOT/linux/build/raycast-enc2" "$NAME" /dev/null 1800 60
else
  sleep 30
fi
wait "$TOPJOB"
cat "$OUT"
# column 9 = %CPU; samples 3-7 lie fully inside the 5-35 s window
awk 'NR>=3 && NR<=7 {s+=$9; n++} END {printf "mean Hyprland CPU (samples 3-7): %.1f %%\n", s/n}' "$OUT"
