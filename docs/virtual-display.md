# Virtual display (Phase 1)

Verified on Hyprland 0.57.2 (Lua config).

## Script
`linux/scripts/virtual-display.sh up|down|status` creates, configures, verifies and
removes the virtual display. `up` is idempotent and checks the live values against the
requested ones. Settings can be overridden with `RAYCAST_MODE`, `RAYCAST_POS`, `RAYCAST_SCALE`.
Defaults: mode 1600x1068@60 (half the tablet panel, same 400:267 aspect ratio, so the client scales exactly 2.0x on both axes), position 4480x0, scale 1.

## Manual commands (what the script runs)
Create:
```bash
hyprctl output create headless
```
Hyprland picks the name and it increments (HEADLESS-1, -2, -3, -4 ...). The script finds it
by diffing `hyprctl monitors -j | jq -r '.[].name'` before and after.

Configure (`hyprctl keyword monitor` fails here with `unknown request`; the config is Lua):
```bash
hyprctl eval 'hl.monitor({ output = "<NAME>", mode = "1600x1068@60", position = "4480x0", scale = 1 })'
```
A fresh headless output starts at scale 2, so scale must be set explicitly.

Remove:
```bash
hyprctl output remove <NAME>
```
Rules set through `eval` belong to the live output and are lost when it is removed
(or after `hyprctl reload`), so every create needs the configure step again.

## Required permanent config
`~/.config/hypr/hyprland.lua` (outside this repo) needs an explicit rule for eDP-1, placed
before the catch-all `output = ""` rule:
```lua
hl.monitor({
    output    = "eDP-1",
    mode      = "1920x1080@165",
    position  = "3200x0",
    scale     = 1.5,
})
```
Without it, the catch-all (`position = "auto"`) re-places eDP-1 to the right of the virtual
output (x=6400), leaving a gap after HDMI-A-1, and the cursor cannot cross between displays.
Verified: with the rule in the file, eDP-1 stays at x=3200 across `down`, `up`, `up`.

## Layout (logical, left to right)
HDMI-A-1 1280-3200 | eDP-1 3200-4480 | virtual 4480-6400

## To verify next
- Actual captured frame size at scale 1 (Phase 2)
- How to recreate the virtual display automatically on login
