# Virtual display (Phase 1)

Verified on Hyprland 0.57.2 (Lua config).

## Create
```bash
hyprctl output create headless
```
Hyprland picks the name and it increments (HEADLESS-1, then HEADLESS-2 after a remove).
Discover it by diffing `hyprctl monitors -j | jq -r '.[].name'` before and after.

## Configure
`hyprctl keyword monitor ...` fails here (`unknown request`) because the config is Lua.
Use `eval`:
```bash
hyprctl eval 'hl.monitor({ output = "<NAME>", mode = "1920x1080@60", position = "4480x0", scale = 1 })'
```
A fresh headless output starts at scale 2, so scale must be set explicitly.

## Verify
```bash
hyprctl monitors -j | jq '.[] | select(.name=="<NAME>") | {name,width,height,refreshRate,x,y,scale}'
```

## Remove
```bash
hyprctl output remove <NAME>
```
Rules set through `eval` belong to the live output; they are gone once it is removed
(or after `hyprctl reload`, which also dropped HEADLESS-1), so every create needs the
configure step again.

## Cursor could not cross between monitors
Cause: `~/.config/hypr/hyprland.lua` had a catch-all rule (`output = ""`, `position = "auto"`)
covering eDP-1. Adding the virtual output made auto-placement move eDP-1 to x=6400,
leaving a gap after HDMI-A-1.
Fix: explicit eDP-1 rule in `hyprland.lua` (outside this repo):
```lua
hl.monitor({ output = "eDP-1", mode = "1920x1080@165", position = "3200x0", scale = 1.5 })
```
Verified: eDP-1 stayed at 3200x0 after creating a new headless output.

## Layout (logical, left to right)
HDMI-A-1 1280-3200 | eDP-1 3200-4480 | virtual 4480-6400

## To verify next
- Actual captured frame size at scale 1 (Phase 2)
- How to recreate the virtual display automatically on login
