# Bureau for ztOS

Architecture proposal · 28 December 2026

Someone receives a budget, fixes the rent, checks the new total, and sends back
an ordinary Excel file. They can do it one-handed, offline, without losing the
chart their colleague added. That is the first end-to-end test for the suite.

## Product boundary

One install, one hub, three editors. A file opened from Files goes straight to
its editor. Launching Bureau opens the hub. A desktop user can open another
window. On a phone, keep one heavy document active and remember the position
in each file. No account, server, project import or Notes section.

Start with local XLSX. Add DOCX reading and targeted corrections, then PPTX
presenting and targeted edits. Each format earns its own create, view, edit
and save capabilities. Do not advertise a working editor for a format until
an exported edit survives reopening in an independent reader.

## What we can share today

Baseline for this proposal is [oel-studio at 4d766ba](https://github.com/EaglesView/oel-studio/tree/4d766babc2b9ad7b35e8dcc063abd478ffb75fd4)
and ztOS at `93ad852`. Relevant paths below are relative to each repository.

| OutilsEnLigne component | Reuse | Work left for the Linux app |
|---|---|---|
| `crates/oel-opc`, `oel-chart` | Package parts, relationships, XML and chart models | Decide which features are safe to edit. A chart model still needs a renderer. |
| `oel-xlsx` | Workbook, styles, import/export, CSV and IronCalc through `engine::Calc` | Typed edits, undo, grid, selection, formula entry and warnings |
| `oel-docx` | Import/export, media and ProseMirror-shaped JSON | Text shaping, reflow, selection and edits that preserve marks, IDs and unknown attributes |
| `oel-pptx` | Deck, resolved layout data, media and package patching | Slide drawing, text measurement, hit testing and presentation controls |
| `packages/engine/src/{types,payload}.ts` | Contract vocabulary and test expectations | A small native session API. Current payloads are `oeldocx-pm@2`, `oelxlsx-workbook@1` and `oelpptx-deck@1`. |
| `packages/{docs,sheets,slides,charts}` | Existing web behavior, examples and parity tests | React components, ProseMirror, Yjs and chart drawing do not come with the Rust crates. |

The web app keeps its Yjs live documents and WebAssembly workers. Native
Bureau starts with single-user Rust sessions. Both exchange standard files.
The mobile app and the Bureau web app maintain separate sessions. Avoid promising linked
copies, collaboration or shared undo history across the two products.

## Runtime

```text
Files / application launcher / optional desktop integration
                       |
      Bureau window — ztOS SDK, Python and PySide6
      hub | document view | grid | presentation view
                       |
           asynchronous private pipes
           commands down, view data and events up
                       |
      office-worker — Rust, on demand per active file
      session, undo, recovery, file ownership, format policy
                       |
      docs adapter     sheets adapter     slides adapter
      oel-docx         oel-xlsx + Calc    oel-pptx
                oel-opc + oel-chart
```

**The window owns interaction.** Navigation, input methods, clipboard,
selection, zoom and transient text composition stay in Qt. Use the SDK's
page stack and app bar. Give each editor its own viewport and scrolling.
Use a painted grid with one real text input for the current cell. Keep
cached rows visible while new rows arrive. Never build a widget per cell or
cross the process boundary for each paint, touch or keystroke.

**The worker owns the file.** Keep one authoritative editable model, an
immutable source package and its media, derived calculation state, revision
and undo history. Start the worker on open, with no persistent daemon. The
hub can draw recent entries from local metadata without parsing every file.
Run the same worker from a command-line test harness. A worker crash should
leave the hub and recovery data usable. A separate process alone provides
no file access isolation.

**Keep the SDK dependency at the edge.** Use a small host adapter for open
and save dialogs, file activation, Back, theme, keyboard occlusion, Start
tiles and search. On standard Linux use Qt and desktop file associations.
Only filenames that the user opts into should appear on Start or in search.
Test in a host window and on ARM64 Wayland from the first build.

### Boundaries and packaging

- Develop Bureau as a standalone application, like Maps and Music. Keep
  `ui/`, `crates/office-core/`, `crates/office-worker/`, integration tests
  and packaging together. Begin with modules per format inside the core.
- Pin the OEL Cargo dependencies to the same Git revision, disable WASM
  bindings and commit the app lockfile. Allow a local Cargo override for
  paired development. Keep codec fixes and reusable computation in OEL with
  fixtures. Put application policy, OS integration and UX in Bureau.
- Preserve OEL's MPL-2.0 notices and publish the matching sources for
  modified OEL files. Track font, icon and other dependency notices separately.
  Use the OutilsEnLigne logo and embossed file icons. Confirm licensing before moving code between
  Music, the SDK and Bureau.
- For development, install the worker beside the app in a versioned private
  directory. Package the UI and matching worker together on Arch ARM64 and
  x86-64. The current SDK bundles its own renderer but has no general Rust
  helper installation contract. Test real installation, upgrade and removal
  before deciding whether to extend the SDK. Never depend on Cargo at launch.

### First protocol

Use `QProcess` with length-prefixed UTF-8 JSON over stdin/stdout, bounded
frames and diagnostics on stderr. Avoid a network listener. Exchange a
protocol version and supported capabilities at startup. Keep file bytes
and the full model inside Rust. Fetch bounded image data separately when
media support lands.

| Request | Result |
|---|---|
| `open(path)` or `create(kind)` | Session, revision, file metadata, capabilities, limitations, sheet or section list |
| `view(sheetId, rect, generation)` | Sparse visible cells, style references, geometry and revision. Add block and slide queries when needed. |
| `apply(baseRevision, command)` | Accepted revision, changed regions and warnings, or rejection with no partial edit |
| `undo`, `redo` | Same revision and invalidation rules as edits |
| `saveCopy(revision, destination)` | Saved revision and path or an actionable error. Add explicit overwrite later. |
| `close` | Acknowledge a clean close or ask for a save, retained draft or discard decision |

Match replies by request ID and session. Serialize mutations. Drop stale
viewport replies after a new scroll or revision. Coalesce outstanding views
and limit the number of returned cells. A timed-out edit must be reconciled
against the recorded revision before retry. Never replay a save blindly.

### A spreadsheet transaction

1. User confirms a typed value for `Budget!B2`. The command identifies a
   stable sheet ID and zero-based coordinates. Retain the style. Distinguish
   text such as `007` from a number. Parse decimal separators in the UI locale
   and keep formula syntax consistent with OEL.
2. Validate the target and prepare the previous and next inputs. Update the
   Workbook and send matching `CellInput` values with their number formats to
   `Calc::apply`. On rejection restore the prior state and rebuild Calc if
   necessary. Calc is a derived index. Updating Calc alone loses the edit
   when exporting.
3. Run `evaluate` once per committed batch. Record the operation for recovery
   and undo. Invalidate changed visible cells and dependencies on other sheets.
   Return display strings separately from editable values and formulas.
4. For supported workbooks, call `fill_cached` on the export snapshot, then
   `export_xlsx` with the original package. Verify the edited cell, dependent
   formula and protected package parts. Never silently turn an unsupported
   formula into text or overwrite a valid cached result with an engine error.

## Protect people's files

**Drafts and saves have different meanings.** Keep the source untouched
while editing. Before accepting edits, persist a private recovery base and
versioned journal under XDG state. Store committed commands with revision
numbers. Bound growth with checkpoints. Show whether edits are recoverable,
saved to the chosen file, or awaiting action after a storage error. A failed
write cannot produce a success indicator. Retain drafts across crashes and
explain recovery or discard on relaunch.

Ship Save a copy first. Write a temporary file in the destination directory,
flush, reopen and validate, then publish without overwriting an existing
destination. For later in-place saving, check for external modifications,
handle permission and link semantics, atomically replace only after validation,
sync the directory and advance the recovery base. If the source changed,
offer another copy. A clean close must never rewrite a file.

Preflight compressed and expanded sizes, part count, image dimensions and
workload before heavy processing. Bound worker memory and time on real phones.
Never execute macros or fetch external relationships on open. Refuse encrypted
or unsupported files with a useful reason. Default to viewing where protected
content, unsupported formulas or fragile structures make a safe edit uncertain.
Distinguish **preserved**, **displayed**, **calculated** and **editable**.

## Interaction design

The reference panorama belongs on the home screen. Inside a file, reclaim
the header area for content. Reserve horizontal dragging for the grid, text
selection or changing slides. The following labels are illustrative.

```text
 Bureau
 recent                pinned                places
 + new    open         Budget.xlsx           Documents
 Budget.xlsx           Talk.pptx             Downloads
   Budget · B2                               On this device
 Report.docx
   Methods
 Talk.pptx
   Slide 4 of 12
```

Use the OutilsEnLigne violet accent and five brand colors in the panorama.
Keep the Metro typography and flat controls. Keep New and Open within thumb reach on an empty hub. New offers
only supported document types. Show a pinned file's last position and missing
file recovery. Keep storage providers behind Places until a real provider exists.

| Surface | Default | Deliberate editing action |
|---|---|---|
| Sheets | Pan, zoom, tap once to inspect a value or formula without raising the keyboard | Tap the value strip to edit above the keyboard. Keep the cell visible. Offer cancel, confirm, next and formula helpers. |
| Documents | Reflow text for the screen, navigate headings and search | Tap Edit to place the caret. Start with safe text runs. Keep complex fields and drawings intact. Offer page preview only when layout is reliable. |
| Slides | Thumb strip, fit-to-screen slide and full-screen presenting | Select a text shape, then edit its text in a bottom panel. Keep the slide visible and warn about overflow. |

An especially useful phone feature is **row view**. Tap a row number to see
the column headings as labels and the row as a form. For the test budget,
show the expense, amount, percentage and date. Keep the hidden code column
out of the form. Edit the amount and see
the share update without scrolling sideways. Use the same cell command and
undo stack as the grid. Ask which row supplies labels when ambiguous. Respect
hidden columns and use column letters when headings are empty.

Back closes the topmost panel or keyboard, then leaves edit mode, then
returns to the caller. Preserve unconfirmed text until explicitly resolved.
In landscape or desktop mode move tools to a side pane and support keyboard
navigation. Keep the same session through rotation. Include fr-CA and English
from the first screen and test accents, composition and copy/paste.

## Delivery and decisions

| Step | Reviewable outcome | Acceptance test |
|---|---|---|
| 1 · Native session | Rust harness and fixture tests, no phone UI required | Repeat the budget edit below, undo, redo, reopen and compare untouched parts. Include an unsupported formula and a failed save. |
| 2 · Phone experiment | Packaged worker, one SDK screen, grid and row view | Use Files to open the workbook on a OnePlus 6. Change rent with the software keyboard, save a copy and reopen. Test on a Galaxy S9 before setting memory targets. |
| 3 · First public preview | Hub, new workbook, recents, pinned files, recovery and bilingual UI | Kill the worker during editing and saving, simulate full storage, modify the source externally and verify the original and draft survive. |
| 4 · Documents | Reflow reader, find, then targeted run edits | Change one word in a styled paragraph. Verify marks, images, tables, headers and unedited parts. Compare against OEL and LibreOffice. |
| 5 · Presentations | Slide renderer, presenter and text corrections | Present offline, correct a title, reopen and verify layouts, themes and untouched animation parts. |

Before expanding Documents, prototype accented text selection, mixed marks,
lists and undo on a real phone. If Qt cannot preserve these affordably,
compare a locally bundled OEL ProseMirror editing surface against the native
prototype for input behavior, memory and fidelity. Keep one owner of live
edits per session. Avoid maintaining two independent rich-text models.

Measure cold launch, time to first visible content, typing latency, scroll
frame times, peak memory, recovery size and idle CPU on both small and large
fixtures. Track results per device. The existing OEL touch plan leaves full
phone editing open. A working web editor alone does not settle those questions.

## Evidence from the planning pass

On x86-64 Linux the five native OEL crates passed **111 tests** with no
failures or ignored tests. Run from the OEL checkout with
`cargo test --locked -p oel-opc -p oel-chart -p oel-docx -p oel-xlsx -p oel-pptx`.

A separate native Rust probe used `fixtures/xlsx/rich.xlsx` and the transaction
above. It changed Budget B2 from 1450.50 to 1500.50. Calc reported 58 changed
formula cells. Reimport returned 2335.50 for Budget B7 and 2336.50 for
Données C1, with both formulas intact. Headless LibreOffice independently
opened the copy and exported the first sheet with the expected rent and total.
All 17 original package part names remained. Eleven parts including the chart,
styles and comments were byte-identical. A shared strings part was added.
Unchanged chart XML does not establish that a chart's cached data is current.
This was a host experiment. Phone performance, visual fidelity, recovery and
Microsoft Office interoperability remain unverified.
