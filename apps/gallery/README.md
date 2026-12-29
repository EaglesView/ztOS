# Gallery

The photos on the phone. Nothing leaves it.

- **camera roll**: only what the camera took (`~/Pictures/ztCamera`, `Camera`, `DCIM`). Other folders are under *albums > other folders*.
- **albums** are lists: adding or removing a photo moves no file. Hold a photo to choose several.
- **deleting** goes to the desktop wastebasket, and comes back from *recently deleted*.
- **stickers**: hold what stands out in a photo, or *more > remove background* and tap it.
- **edit** saves a copy beside the original.
- **search**: what is in the photo, a date, a file, album or folder name. Photos are looked through while the app is open.

`native/brain.c` runs the models (U²-Net small for cut-outs, CLIP ViT-B/32 for search) in a process of its own that ends after 45 idle seconds; `native/pixels.c` does light, edges and scores.

    ZIG=/path/to/zig ZTOS_PASSWORD=... ./install.sh       # to the phone
    python3 build.py host --parts && python3 build.py models
    CLIP=build/search python3 tests/test_gallery.py        # on this computer
- **videos** are among the photos, marked with their length. Tap one to play it: pause, ten seconds back or on, a bar to drag, sound on or off. Held sideways, picture and buttons turn. It needs `mpv` (libmpv) and `ffmpeg`, and decodes on the processor.
- **sideways** it all lies across: more photos in a row, a photo alone on the whole screen until a tap, and the editor's tools beside the picture. The shell does the turning: `rotation = on`, or `rotation_apps = ztos.ca.ztos.gallery, ca.ztos.gallery` in its config for this app alone.
