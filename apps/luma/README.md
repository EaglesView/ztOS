# Zorro and Gallery for ztOS

Zorro is a local Metro chat app and photo editor. The Zorro theme is visual only. The default model is LiquidAI LFM2.5-1.2B-Instruct
(Q4_K_M, 731 MB). Optional downloads offer Qwen3.5-2B in text mode and LFM2.5-VL-1.6B for photos. Inference
runs on the CPU with four threads, one slot, 4096 context tokens and a 512-token
reply limit. The model unloads after 90 seconds of inactivity.

## Try it

From the prepared workspace, run `./dist/zorro-host` on x86-64 Linux, or run
`./deploy.sh` to copy the ARM64 app and local model over USB to a OnePlus 6
running ztOS. The default SSH destination is `alarm@172.16.42.1`. An explicit
destination is accepted as the first argument. Open Zorro or Gallery from the phone app list.
Allow about 1.6 GB of free space on the device for staging an offline installation.

When upgrading Luma, use `ZORRO_APP_ONLY=1 ./deploy.sh` to skip model transfer.
The existing app ID `ca.ztos.luma` and data directory preserve chat history,
installed models and the selected model. Close and reopen a running copy after updating.

The standalone ARM64 tar archive can also be extracted on the phone. Run
`./install.sh` in its directory as the regular user. It verifies and installs
the bundled model, SDK executable, launcher entries and icons. Use the same script
for a desktop install from this workspace. No system-wide service is installed.

With only a standalone executable, tap the model name and choose Download.
Downloads come from Hugging Face, pinned by revision, size and SHA-256. Models
are stored under `$XDG_DATA_HOME/luma/models` (usually `~/.local/share/luma/models`).
A portable executable can also read the model from a sibling `models/` directory.
The initial model is LFM. Switch models through the model name under the title.

## Gallery and stickers

Open **Gallery** or run `./dist/zorro-host --gallery`. Gallery shares the Zorro
package and cutout model and has its own launcher. No chat model is required.
The **photos** tab shows images under the system pictures folder, newest first.
Tap a photo to view it. Swipe between photos, or hold a subject for half a
second to start selection. The ring shows where the selection started. You
can release while it processes. Drag the lifted cutout to inspect its edges.
Cancel or press Back to drop it without writing a file.

**Save sticker** writes a cropped, transparent PNG in the lowercase
`stickers` subdirectory of the system pictures folder (usually
`~/Pictures/stickers/`). The preview outline and drag position are not
exported. Existing files are preserved. Open the **stickers** tab to see
saved cutouts. Tap a tab to refresh it.

The model detects prominent foreground regions. The press selects a connected
region of that mask. Touching subjects can lift together and a small or
low-contrast subject may be missed. Try pressing the center of the subject.
The Gallery launcher accepts one image path or file URL and leaves the system's
default image viewer unchanged.

## Photos

* Tap **Edit a photo** or choose a JPEG, PNG, WebP or BMP through the paperclip.
  Use **Remove background** for a local cutout, or rotate, mirror or convert
  to grayscale. Hold the preview to compare. Reset restores the starting image.
  **Save copy** writes a full-resolution PNG in the Zorro subfolder of the
  system pictures directory. A number is added when the name is already taken.
* Cutouts work offline with no chat weights. The bundled U²-Net-P model
  estimates a prominent subject at 320 × 320 and scales the mask to the input
  size. Fine edges, multiple subjects and busy backgrounds can be challenging.
  Existing transparency is preserved. The tool cannot generate or fill content.
* **Ask about this photo** attaches the current preview to chat. Choose
  **LFM2.5-VL · 1.6B** and download its two files (1.31 GB total) on first use.
  With both files present, attaching a photo selects that model automatically.
  Chat receives a JPEG preview up to 448 pixels on its longest side. Small text
  can be hard to read. Detach the photo with × or start a new chat when done.
  On systems with Tesseract and English language data, **Read text from original**
  can extract words from the full image for use with any chat model.
* Tap a sent thumbnail to open the exact 448-pixel-or-smaller preview used by
  the model. Back returns to the conversation. Previews are saved as private
  JPEGs under `luma/previews/` and reused across turns. Deleting the last
  saved chat that references a preview, or aging it out of the history,
  removes that preview. Messages from older builds have filenames only.
* Other apps can open the editor with a single file path or file URL as an
  argument. Pass the path as a separate argument when calling from code.
  The desktop entry advertises supported image formats for Open With. No
  default viewer is changed. The user chooses whether to save a copy.

```sh
"${XDG_DATA_HOME:-$HOME/.local/share}/ztos/apps/ca.ztos.luma" "$HOME/Pictures/photo.jpg"
```

On the OnePlus 6, a cold cutout of the 960 × 1280 sample in
`docs/devices/oneplus-fajita-fajita/photo.jpg` took about four seconds.
LFM2.5-VL identified the phone in about 70 seconds including model startup.
These are measurements for one example. Time varies with image and question.

## Chat and files

* Enter sends. Shift+Enter inserts a line. The square stops a reply.
  Copy beside a reply puts the original Markdown on the clipboard.
* Use the paperclip to attach a local text, Markdown, code, CSV, DOCX,
  XLSX or PPTX file. PDF text requires Poppler's `pdftotext`.
* Tap the attachment name to see the excerpts for your draft question.
  Ask focused questions using names or numbers from the source. Long files
  are sampled or ranked by keyword matches. A summary may omit material.
  Office parsing covers paragraphs, slide text, and worksheet values.
  It does not recalculate formulas or recover text inside diagrams.
* Text limit is 2 MiB. Attachments can be up to 24 MiB, images up to 16 MP.
  The app reads one chosen file at a time. It has no command execution,
  automatic file selection or write-back tool. Check generated answers.
* The plus starts a new chat. The clock opens the last 20 local chats.
  Clear an entry there using ×. Questions, replies and attachment names
  are stored in plain text in `luma/history.json` under the data directory.
  Original attachments stay in memory for the active chat. A reply may quote
  sensitive text. Reattach files when reopening a conversation.
* The app talks to its own llama.cpp child through a private Unix socket.
  No TCP listener, account or cloud inference is required. Image processing stays local.

## Rebuild

Use the [ztOS SDK prerequisites](../../sdk/README.md), Python 3.11+, curl,
PySide6, a C compiler and a Linux system with OpenMP, OpenSSL 3 and libstdc++. The build
fetches the pinned llama.cpp CPU release, ONNX Runtime and cutout weights.
Cross-compiling the helper from x86-64 to ARM64 requires Zig (tested with
0.14.1). Set `ZIG` to the executable path if needed. Pass `--archive PATH` to
use a cached tarball. The binaries stay in dist/. The SDK's generic output
and runtime/ represent the most recent target built.

```sh
python3 build.py host
python3 build.py aarch64
python3 -m unittest discover -s tests -v
```

To prepare an offline package after building, put the verified
`LFM2.5-1.2B-Instruct-Q4_K_M.gguf` in `dist/models/` and run

```sh
tar -cf dist/zorro-oneplus6.tar README.md icon.svg gallery.svg install.sh LFM-LICENSE dist/zorro-aarch64 dist/models/LFM2.5-1.2B-Instruct-Q4_K_M.gguf
```

The [llama.cpp b13774](https://github.com/ggml-org/llama.cpp/releases/tag/b13774)
license is included in the executable under app/runtime/LICENSE.
[LiquidAI weights](https://huggingface.co/LiquidAI/LFM2.5-1.2B-Instruct-GGUF)
are unmodified. See [LFM-LICENSE](LFM-LICENSE) for terms, including the
commercial use limitation. [Qwen3.5-2B](https://huggingface.co/unsloth/Qwen3.5-2B-GGUF)
is optional and is not included in the offline bundle.

[LiquidAI LFM2.5-VL](https://huggingface.co/LiquidAI/LFM2.5-VL-1.6B-GGUF)
uses Q4_K_M weights and a Q8_0 vision projector. They are downloaded together
on request. [U²-Net-P](https://github.com/xuebinqin/U-2-Net) is bundled in
[ONNX format from rembg](https://github.com/danielgatis/rembg/releases/tag/v0.0.0).
See [U2NET-LICENSE](U2NET-LICENSE). The CPU library from
[ONNX Runtime 1.23.2](https://github.com/microsoft/onnxruntime/releases/tag/v1.23.2)
ships with ORT-LICENSE and ORT-ThirdPartyNotices.txt in app/runtime.
