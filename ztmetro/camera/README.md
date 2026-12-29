# ztCamera

Lumia Camera style viewfinder with right-side photo/video shutter, five manual
control arcs, camera roll preview, framing grid, self-timer and source menu.
ZrnMetroCore owns Wayland/input; GLES draws the frame and cached Cairo control
surfaces as textures. The animated test scene and YUYV conversion run on CPU;
this is not a GPU ISP. No extra service or camera module is started.

Build **on the phone** in a private copy of `~/ztmetro-phase2`:

```sh
make camera/ztcamera
```

The parent Makefile already includes this target in `all` and has installation
rules for the executable, desktop file and SVG. This task does not change that
shared file. Install only camera artifacts while others work:

```sh
sudo cp -an /usr/local/bin/ztcamera /usr/local/bin/ztcamera.before-camera
sudo install -Dm755 camera/ztcamera /usr/local/bin/ztcamera
sudo install -Dm644 camera/ztcamera.desktop /usr/local/share/applications/ztcamera.desktop
sudo install -Dm644 camera/ztcamera.svg /usr/local/share/icons/hicolor/scalable/apps/ztcamera.svg
```

Skip the backup command if no old executable exists. Do not overwrite an existing
backup. Restart only this app; no compositor restart is needed. The shell's
existing Camera mapping and app-list glyph use Segoe UI Symbol U+E114; the photo
shutter now uses the same glyph. The SVG remains an icon-theme fallback.

## Sources

* The OnePlus 6's front camera (`quad-source.h`, a Sony IMX371 through the kernel's
  camss): used when the front is chosen and that sensor is there. Its colours come in
  2x2 blocks, which libcamera's software ISP reads as a plain Bayer frame: grey, with a
  lattice of dots. Each block is made one pixel here, 2328x1724, and the GPU does the
  rest. The viewfinder shows all a photo takes in and is a mirror, photos are not; a
  photo is six frames merged, with what is too bright in them from three darker ones.
  Every number in it was measured on the phone, see the top of the file. White balance, ISO,
  shutter speed and exposure dials work; focus is fixed.

* The OnePlus 6's rear cameras (same file). The main one (IMX519) is read at half size
  for the viewfinder and photos, in full (16 MP) if the menu asks for it, and from 1.7x its middle
  in full, so zoom to about 2x costs a photo no detail. The second one (IMX376) sees the
  same view 1.06 times larger, in 5 MP: it is no telephoto lens, so zoom does not switch to
  it; the lens button does. Pinch or tap 1/2/4 to zoom (to 6x), tap the picture to focus
  there; it focuses again by itself when the scene changes. The flash button goes off,
  auto, on, lamp: it is the LEDs' steady light, not their short, brighter strobe. It needs
  `71-ztos-camera-light.rules` (devices/oneplus-enchilada), which also lets the main sensor
  start reliably. Not calibrated yet: the rear colour matrix (no reference photo) and
  corner fall-off (no white sheet); the infinity end of the focus dial is a guess.

* If `/dev/zrn-cam` exists (`camera/driver`, loaded by hand, never at boot): the real
  cameras, RAW with no ISP. The GPU reads each frame directly from the driver and makes
  the picture; see `../../camera/README.md`, Image quality. The facing button goes rear,
  front, IR; IR has no picture yet, so it says so and shows the labelled test scene. The
  aperture button toggles F1.5 and F2.4 on the rear, inside the driver's move limit.
  Photos are full size, 12 MP rear and 8 MP front, upright, the front mirrored like its
  viewfinder. Under DotMatrix the viewfinder is dots, but the camera-roll thumbnail is
  still a plain picture and the shutter glyph draws wrong.
* Default: `/dev/video0` if accessible, otherwise a labelled animated test scene.
* `--device /dev/videoN`: single-plane V4L2 capture, MMAP streaming, negotiated
  YUYV at a requested 640x480. Failed setup falls back to the labelled scene.
  Multi-planar, Bayer, MJPEG and media-graph setup are not implemented.
* `--replay FILE --size 640x480 --rate 15`: headerless packed YUYV frames,
  looped. Width must be even; dimensions must be 16–4096. Partial final frames
  are ignored. Invalid sources fall back to the scene.
* `--render OUT.png [dial 0-4]`: offline reference image of the scene/UI;
  this is not a compositor screenshot or proof of phone rendering.

Dials change simulated exposure, WB, ISO grain, focus and slow-shutter trails.
For V4L2/replay only exposure and WB are applied in software. Sensor-side manual
controls and hardware autofocus are not wired. Front/rear toggles select test
fixtures only; real source switching uses the source menu or `--device`.

Photos save full source frames (not the cropped portrait preview) as JPEG under
`~/Pictures/ztCamera`. The thumbnail opens the newest photo.

### Video on the OnePlus 6

MP4: 1080x1920, H.264 at 16 Mbit/s and AAC, 30 frames a second from the rear and front
cameras alike (`recorder.h`). It is built around the frame rate: no exposure is longer
than a 30th, so a dim room is noisier and not slower. The zoom is smooth and all from
the half-size read-out, because changing over takes the picture away for a moment; past
about 1.2x there are fewer sensor pixels than the file has. Held sideways it is 1920x1080, and
stays as it began. Focus holds while recording
and a tap asks for it anew. The file is written in pieces and made ordinary at the end,
so one from a crash still plays. x264 on the processor makes it (about two of eight
cores): the phone's own encoder (venus, kernel 7.1-rc1) crashed in a test and hung the
system until a restart. Needs `x264`, `gst-plugins-good`, `-bad` (fdkaacenc) and
PulseAudio's or PipeWire's server; without x264's headers video is as below.

### A photo, without waiting

The frames of a photo are collected as they come, a thread lays them together, and the
viewfinder goes on. On the OnePlus 6 that is 0.2 to 0.5 s of holding still and about 0.6 s
of work after it; a dim scene takes up to a second. All 16 MP are read only if asked for in
the menu: 1.6 s, 2 s of work after it, and only in good light.

### Shape and size

The menu has them for photos (4:3, 1:1, 16:9, the screen's; as they come, 16 MP, 1080 or 720
pixels across) and, in video mode, for videos (1080p, 720p). A photo is cut and made smaller
as it is saved. They are kept in `~/.config/ztcamera`.

### Light where it is tapped

A tap focuses, and measures the light there. While the brackets show, sliding up or down
anywhere on the picture makes it brighter or darker by up to three stops, on top of the
exposure dial. The next tap begins anew, and so does another scene.

### Held sideways

Photos and videos are saved the way the phone is held, and the buttons' signs turn with it.
The camera reads that from `$XDG_RUNTIME_DIR/ztos-orientation` (`sensord/ztos-ssc-orient.c`);
without the file everything is upright. The thumbnail shows videos too (ffmpeg takes out
the first picture), and a tap on one plays it in the Gallery.

### Video from any other source

BGRA frames at up to 15 fps, without audio or a container, with a 48 MiB safety cap.
Disk errors stop recording. Convert with the dimensions of the selected source:

```sh
ffmpeg -f rawvideo -pixel_format bgra -video_size 640x480 -framerate 15 -i VID_file.bgra video.mp4
```

The recording cadence depends on incoming frames and load; raw files do not
carry timestamps. This is a testable recording path, not production video.

## Validation

Run `sh camera/check.sh` from `ztmetro/` **on the phone**. It builds the app and
regression harness in that private checkout, checks replay validation and padded
YUYV rows, tests non-overwriting captures, and renders all five dial references.
It requires the normal app dependencies; it does not access camera hardware.
Then launch `ztcamera`, capture the screen with `grim`, and exercise photo,
thumbnail, each dial, source fallback, front test card and video start/stop.
Inspect actual screenshots before declaring UI complete. See the task report
at `../../camera/SWARM.md` for what was actually verified this session.

Visual references:

* https://allaboutwindowsphone.com/reviews/item/18067_Nokia_Lumia_1020-the_camera.php
* https://allaboutwindowsphone.com/features/item/22261_Lumia_Camera_for_the_1020_retu.php
* https://blogs.windows.com/devices/2013/10/25/nokia-camera-combining-best-nokia-camera-apps/

The reference uses translucent controls over a full viewfinder, five manual
settings, curved dials and a shutter cluster. This app adapts those elements to
the S9 portrait viewport. Phone screenshots and checks are recorded in `../../camera/SWARM.md`. The
scene runs around 21–27 fps; 60 fps smoothness and pixel matching are not claimed.
