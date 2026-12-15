#!/usr/bin/env bash
# Create, configure, verify and remove the Raycast virtual display (Hyprland headless output).
# Usage: virtual-display.sh up | down | status
set -euo pipefail

# 1600x1068 = half of the tablet panel (3200x2136): same aspect ratio (400:267), so the
# client scales exactly 2.0x on both axes and nothing is stretched or letterboxed.
MODE="${RAYCAST_MODE:-1600x1068@60}"
POS="${RAYCAST_POS:-4480x0}"
SCALE="${RAYCAST_SCALE:-1}"

names()    { hyprctl monitors -j | jq -r '.[].name'; }
headless() { names | grep '^HEADLESS-' || true; }

up() {
    local name
    name="$(headless | head -n1)"
    if [ -z "$name" ]; then
        local before after
        before="$(names | sort)"
        hyprctl output create headless >/dev/null
        sleep 1
        after="$(names | sort)"
        name="$(comm -13 <(echo "$before") <(echo "$after"))"
        [ -n "$name" ] || { echo "error: no new output appeared" >&2; exit 1; }
    fi

    # Rules set via eval belong to the live output, so apply them on every up.
    hyprctl eval "hl.monitor({ output = \"$name\", mode = \"$MODE\", position = \"$POS\", scale = $SCALE })" >/dev/null
    sleep 1

    local got want_w want_h
    want_w="${MODE%%x*}"
    want_h="${MODE#*x}"; want_h="${want_h%%@*}"
    got="$(hyprctl monitors -j | jq -c --arg n "$name" '.[] | select(.name==$n) | {name,width,height,refreshRate,x,y,scale}')"
    echo "$got"

    echo "$got" | jq -e --argjson w "$want_w" --argjson h "$want_h" --argjson s "$SCALE" \
        --arg p "$POS" '.width==$w and .height==$h and .scale==$s and (("\(.x)x\(.y)")==$p)' >/dev/null \
        && echo "OK: $name configured" \
        || { echo "error: $name does not match requested settings" >&2; exit 1; }
}

down() {
    local n
    for n in $(headless); do
        hyprctl output remove "$n" >/dev/null
        echo "removed $n"
    done
}

status() {
    hyprctl monitors -j | jq -c '.[] | {name,width,height,refreshRate,x,y,scale}'
}

case "${1:-}" in
    up) up ;;
    down) down ;;
    status) status ;;
    *) echo "usage: $0 up|down|status" >&2; exit 2 ;;
esac
