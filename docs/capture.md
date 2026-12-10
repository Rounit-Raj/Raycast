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
- Intel VAAPI/QSV: untested. `vainfo` failed on its default display and the first VAAPI
  test pointed at the NVIDIA node. Retest against `/dev/dri/renderD129`.

## Capture test (wf-recorder -> NVENC)
```bash
wf-recorder -o HEADLESS-N -c h264_nvenc -f out.mp4
```
- The virtual output is captured at **1920x1080** (scale 1).
- Empty monitor: 3 frames in about 4.9 s.
- Moving 30 fps test window: 235 frames in 4.91 s (about 48 fps average; the reason it is
  above 30 is unexplained).
- Conclusion: capture is damage-driven, so a static screen produces very few frames.
  The streamer must handle idle periods (resend or timestamp frames).
- Test window moved with:
  `hyprctl eval 'hl.dispatch(hl.dsp.window.move({ monitor = "HEADLESS-N" }))'`

## Sustained 60 fps test (ffplay testsrc2 1280x720@60 on the virtual output)
- 705 frames in 11.94 s (about 59 fps); mean packet spacing 16.96 ms.
- 9 gaps over 25 ms, max 66.89 ms (about 4 frames). Gaps at 0.32 s, 1.25 s, 1.42 s, 1.45 s,
  3.04 s, 3.07 s, 3.12 s, 6.07 s, 6.94 s; most are about 33 ms (2 frames).
  Cause not identified (test source, compositor or capture).
- GPU, system-wide (includes Hyprland and ffplay): NVENC 8-17%, sm 7-34%.
- CPU, one 5 s sample each: wf-recorder about 31% of one core; Hyprland about 29% without
  recording and 26% during recording (no measurable difference).
- CPU measured from /proc/<pid>/stat (utime + stime delta over a known interval).

## To verify next
- Whether wf-recorder passes frames by DMA-BUF or through system memory
  (compare CPU with and without `--no-dmabuf`)
- Source of the 33-67 ms stalls (test source vs capture path)
- Intel hardware encode against `/dev/dri/renderD129`
- Which capture protocol to use from C++ (wlr-screencopy vs ext-image-copy-capture)
