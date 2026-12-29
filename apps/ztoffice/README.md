# Bureau · preview 0.1.4

A local document hub for ztOS. The Python/Qt window runs on the ztOS SDK.
A Rust process opens one file at a time using the same Office codecs as
[OutilsEnLigne](https://github.com/EaglesView/oel-studio). No account,
browser or running server is required.

The hub caches its pages and five parallax strips on the ztOS GLES layer.
During a swipe the GPU moves these textures. When the page settles, live
Qt widgets handle taps and vertical scrolling. Set `ZTOS_GL=0` to test
the software fallback.

## Try the build

From this directory on an x86-64 Linux desktop with system Python 3.11+
and PySide6, run `./dist/ztoffice-host`. On a ztOS phone, the corresponding
single executable is `dist/ztoffice-aarch64`. Both accept a file path or a
local file URI as the first argument. The SDK launcher uses isolated Python,
so a user-site pip package alone may be invisible. To use a virtual
environment, set `ZTOS_PYTHON` to its Python executable.

Open the **Monthly budget** example, select B2 and tap its value above
the bottom toolbar. Enter 1500 and confirm. The total on row 6 becomes
2105. Tap a row number to edit the row as a form. Try undo and redo,
then **save a copy** with a fresh name. Back goes to the grid first if a
row is open. Return to Recent to pin the saved workbook.

The UI follows the system language. Use `ZTOFFICE_LANG=fr` or
`ZTOFFICE_LANG=en` to override it. Engine errors and Excel formula syntax
are in English. Use a decimal point in numbers. Prefix a value with an
apostrophe to force text.

## Build from source

Run these commands inside `apps/ztoffice`. A recent Rust toolchain with
edition 2024 support, Git, tar and the [SDK prerequisites](../../sdk/README.md)
are required. The SDK launcher and renderer are bundled in the output.

```sh
./build.sh host
python3 main.py
python3 -m unittest discover -s tests -v
```

`prepare.sh` exports five crates at a fixed revision from the adjacent
OEL checkout. Set `OEL_DIR` to use a different checkout. If necessary it
fetches the revision from GitHub into an ignored build directory. The
upstream tree stays untouched. Cargo.lock pins transitive dependencies.
After preparation, ordinary `cargo build --release --locked` is sufficient
for source-mode development.

Cross-build on x86-64 with rustup and the included Rust linker.

```sh
rustup target add aarch64-unknown-linux-musl
./build.sh aarch64
OFFICE_TEST_WORKER='qemu-aarch64 ./worker-native' python3 tests/test_worker.py -v
```

Use the architecture-specific copies in `dist/`. The SDK output
`dist/ca.outilsenligne.office` and staged `worker-native` always refer to
the **last** target built. Run the ARM build last before SDK installation.
Alternatively, copy `install.sh`, `icon.svg` and `dist/ztoffice-aarch64`
with this directory layout to a phone and run `./install.sh` there.
The installer also works on desktop with the host build. It registers
an Open With entry for the current user without requesting root or
setting default applications. Installation is optional.

## Scope and limits

- XLSX includes sheet switching, sparse grid, a row form, literals, formulas
  and recalculation. Row view uses row 1 for labels. Hidden rows and columns
  are omitted. Complex formatting, charts and merged regions are not drawn.
  Some unsupported formulas prevent opening or editing a workbook.
- DOCX supports inline editing. Tap where you want the caret in a simple paragraph, edit
  more paragraphs if needed and choose **done**. Enter inserts a new paragraph.
  **Cancel** reverts the pending edits. Complex paragraphs stay read-only.
- PPTX shows a text preview with approximate positions and text sizes.
  Navigate slides, edit simple text shapes and duplicate slides. Media,
  animations, backgrounds and master artwork are absent from the preview.
- Only new destinations are accepted. Saving needs a filesystem supporting
  hard links. Changes are applied to a copy of the original model. Reopen
  important exports in another reader before relying on them.
- A confirmed change writes an Office-format recovery snapshot under
  `$XDG_STATE_HOME/ztoffice` (default `~/.local/state/ztoffice`). Unsaved
  snapshots appear on Recent after restart. Saving or explicitly discarding
  removes the draft. Unconfirmed text and undo history do not survive exit.
  File paths and pins are local in `library.json` there.
- This preview processes trusted, ordinary local files. It limits compressed
  input to 16 MiB, declared expanded size to 64 MiB, and package entries to
  4,096. The worker rebuilds the view from a bounded command history on
  each edit. Limits include 25,000 populated cells, 2,000 document blocks
  and 1,000 changes per session. The worker is not a sandbox.
- See [the design](../../design/office.md) for longer-term goals and
  [notices](NOTICE.md) for upstream source and license details.
