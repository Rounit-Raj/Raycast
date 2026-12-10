# Capture and encode (Phase 2, in progress)

Verified on Hyprland 0.57.2, NVIDIA RTX 5050 (driver 620.70.06), ffmpeg 9.0.2.

## Capture protocols exposed by Hyprland (from `wayland-info`)
- `zwlr_screencopy_manager_v1` (v3)
- `ext_image_copy_capture_manager_v1` (v1), plus `ext_output_image_capture_source_manager_v1`
- also `ext_foreign_toplevel_image_capture_source_manager_v1`, `hyprland_workspace_image_capture_source_manager_v1`
`xdg-desktop-portal-hyprland` is not installed and was not needed for the tests below.

## GPUs and render nodes (from `/dev/dri/by-path`)
- `renderD128` = NVIDIA (01:00.0)
- `renderD129` = Intel (00:02.0)

## Encoders (ffmpeg 9.0.2)
- Compiled in: libx264, h264_nvenc, hevc_nvenc, h264_vaapi, h264_qsv, others
- `h264_nvenc`: works (1080p60 test pattern encoded with no errors)
- Intel VAAPI/QSV: untested. `vainfo` failed on its default display and my first VAAPI
  test pointed at the NVIDIA node. Retest against `/dev/dri/renderD129`.

## Capture test (wf-recorder -> NVENC)
```bash
wf-recorder -o HEADLESS-N -c h264_nvenc -f out.mp4
```
- The virtual output is captured at **1920x1080** (scale 1).
- Empty monitor: 3 frames in about 4.9 s.
- With a moving test window on the virtual output: 235 frames in 4.91 s (about 48 fps average).
- Conclusion: capture is damage-driven, so a static screen produces very few frames.
  The streamer must handle idle periods (resend or timestamp frames).
- Test window was moved with:
  `hyprctl eval 'hl.dispatch(hl.dsp.window.move({ monitor = "HEADLESS-N" }))'`

## To verify next
- Frame rate with a 60 fps source and CPU/GPU cost of the capture path
- Intel hardware encode against `/dev/dri/renderD129`
- Which capture protocol to use from C++ (wlr-screencopy vs ext-image-copy-capture)
