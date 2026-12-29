# The OnePlus 6's cameras

As of 28 December 2026 all three cameras work in ztCamera, on a mainline kernel (7.1-rc1):
focus, zoom, flash, photos, and video with sound. This page is what works, what was
learned, and what is still open. How the app does it is in `ztmetro/camera/README.md`.

## What works

| | Main (IMX519) | Second rear (IMX376) | Front (IMX371) |
|---|---|---|---|
| Standard photo | yes | yes | yes |
| 16 MP photo | yes, from the menu | no, 5 MP read-out | no, 4 MP |
| Focus | by itself, by a tap, or by the dial | the same | fixed |
| Flash | the LEDs' steady light | the same | none |
| Video, 30 frames a second with sound | yes | yes | yes |

- Zoom to 6x, by a pinch or 1/2/4, also while recording.
- A tap focuses and measures the light there; a slide up or down makes it brighter or darker.
- Dials for exposure, white balance, ISO, shutter speed and focus.
- Shapes: 4:3, 1:1, 16:9, the whole screen. Sizes: 16 MP, 1080p, 720p.
- Photos and videos are saved the way the phone is held, and the icons turn with it.
- The Gallery shows both, plays videos, and turns with the phone.

## Measured on the phone, main camera

- A photo: 0.2 to 0.5 s of holding still, about 1 s in dim light, then about 0.6 s of work
  while the viewfinder goes on. 16 MP: 1.6 s, then about 2 s.
- Video: 30.0 frames a second with none lost in the last four clips, one of them while the
  icons turned.

## What was learned

- **There is no telephoto lens.** Both rear cameras see the same view, the second 1.06
  times larger, so zoom stays on the main one and the lens button picks the second.
- **The front sensor's colours come in 2x2 blocks**, though its driver reports a plain
  pattern. Read as plain, the picture is grey with a lattice of dots.
- **The main sensor gave no frames in about half of its starts** while the lens motor still
  had power. `71-ztos-camera-light.rules` cuts it at once: 40 good starts of 40.
- **Do not use the phone's video encoder (venus, `/dev/video12`) on this kernel.** It crashed
  and hung the system until a restart. x264 on the processor makes the videos instead.
- The settings were derived by measuring this phone, not copied from another tuning.

## Still open

- Not tried since photos were moved to the background: flash, zoomed photos, the front camera.
- Not tried: the front camera held sideways, and the left edge up in the hand (simulated only).
- The rear colours are a guess until there is a reference photo, and the darker corners are
  not corrected until there is a shot of a white sheet.
- The far end of the focus dial is a guess.
- Video loses sharpness past about 1.2x zoom.
- All of this was measured on one phone.
