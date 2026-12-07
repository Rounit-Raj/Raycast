# Environment (verified from command output)

## Compositor
- Hyprland 0.57.2, Wayland session (`wayland-1`)
- Aquamarine 0.16.0

## Monitors
| Name | Mode | Position | Scale |
|------|------|----------|-------|
| eDP-1 (laptop, BOE) | 1920x1080@165 | 3200x0 | 1.5 |
| HDMI-A-1 (Lenovo Legion 24-10) | 1920x1080@240 | 1280x0 | 1 |

## GPUs
- Intel Raptor Lake-P UHD Graphics, driver `i915`
- NVIDIA GeForce RTX 5050 Max-Q (GB207M), driver `nvidia`

## To verify next
- Whether `hyprctl output create headless` works on this version
- Which GPU each monitor is wired to
- Which hardware encoders are usable (VAAPI on Intel, NVENC on NVIDIA)
