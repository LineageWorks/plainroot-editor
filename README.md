# Plainroot Editor

In the Plainroot development workspace, Editor is built and run from the
`plainroot-desktop-consumers` root. Its build uses uninstalled libraries from
the sibling `plainroot-api` root; the Consumers README documents the workspace
commands. The `scripts/build.sh` and `scripts/run.sh` helpers delegate to that
workspace so Editor does not configure against system-installed Plainroot
libraries.

Plainroot Editor is a keyboard-first plain-text editor written in C++. It uses
the Plainroot Toolkit's native C++ consumer pattern. Its View submenu offers
optional source highlighting and an on-demand Markdown preview.

## Ordinary document library

The editor installs `plainroot-editor-document` for native applications that
provide their own editing surface. Discover it through pkg-config and include
`<plainroot/editor/document.h>`. The interface exposes a bounded UTF-8 open,
edits and undo/redo, and conflict-checked saves that preserve BOM and line
endings. It shares the standalone editor's ordinary document model. The
standalone application owns the file-backed editing path and its session state.

## First release scope

- Insert and delete text with the multiline text area, including character,
  word, line, and page navigation and selection.
- Cut, copy, and paste through the toolkit's Wayland text clipboard.
- Undo and redo with adjacent typing and backspace edits grouped together.
- Literal, case-sensitive Find and Replace in an inline panel. Enter finds the
  next match and Escape returns focus to the document.
- Edit → View → Focus mode hides Files and restores the previous sidebar
  preference on return. At compact widths, Files opens a navigation sheet.
- Create, open files, browse a selected folder in a file sidebar, reload from
  disk, save, save-as, revert, and go to line.
- Recover untitled files from the private
  `$XDG_CACHE_HOME/plainroot/editor/drafts` cache (or
  `~/.cache/plainroot/editor/drafts` when `XDG_CACHE_HOME` is unset. Draft
  snapshots are written asynchronously; later edits are saved after a short
  quiet period. Unsaved files remain available after closing the editor and
  appear in the sidebar on the next launch. **New** opens a blank document;
  the editor creates its recovery draft when the user starts typing. Switching
  between cached drafts keeps each draft independently recoverable. Saving or
  explicitly discarding one removes its recovery copy.
- Restore the last open folder and document list, including recoverable drafts
  and the active document. Session state is stored at
  `$XDG_STATE_HOME/plainroot/editor/session-v1` (or
  `~/.local/state/plainroot/editor/session-v1` when `XDG_STATE_HOME` is unset).
  A file passed on the command line opens directly and replaces the restored
  document list. When there is no open document, the editor shows a welcome
  view with actions to create a document, open a file, or browse a folder; it
  does not create an untitled document automatically.
- UTF-8 documents, including ASCII-compatible text. The original UTF-8 BOM and
  the first detected line-ending style (LF, CRLF, or CR) are preserved when
  saving. Invalid UTF-8 and files containing NUL bytes are rejected.
- The editor uses its whole-document path for files below 8 MiB and its
  file-backed path for files from 8 through 256 MiB by default.
  The large-document path has exercised 256 MiB files, including early
  bounded editing, undo/redo, and asynchronous saving while a long line is
  still indexing. A clean 30-run 256 MiB mixed-script
  long-line profile with wallpaperd active measured p95/p99 action-to-present
  latency of 43.0/43.8 ms for first entry, 43.4/43.9 ms for next-window
  navigation, and 49.3/50.1 ms for pointer drag. Its extra private memory
  peaked at 52,748 KiB, and all 60 saved-byte comparisons passed. This is a
  local workload profile, not cross-hardware acceptance. Long-line bidi
  analysis advances in bounded worker slices and resumes when a newer viewport
  cancels the current slice. A separate 30-run 256 MiB ordinary-row profile
  completed 15,000
  synthetic navigation actions and 15,000 4 KiB edits across 4,194,304 rows.
  Viewport synchronization p95/p99 was 3.226/3.643 ms for navigation and
  4.015/4.654 ms for edits; action-to-presented-frame p95/p99 was
  32.582/48.882 ms and 48.945/49.135 ms, respectively. First viewport
  presentation was 57.277 ms p95, and additional private memory was 9,384 KiB
  p95. This headless synthetic-input run met the provisional ordinary-row
  profile targets on this machine, but does not establish physical 60 Hz
  behavior. A separate page-cache-controlled first-viewport matrix on the same
  fixture measured 63.758 ms p95 for 30 cold opens and 63.888 ms p95 for 30
  fully resident warm opens. On the 256 MiB single-line fixture, 30 cold and
  30 warm opens presented the line-1 viewport before indexing completed, with
  57.139 ms and 55.947 ms open-to-presented p95, respectively. The separate
  cross-window pointer-drag presentation target passed in its app-only 30-run
  profile at 49.009 ms p95 / 49.107 ms p99 with FIFO, narrowly meeting the
  50 ms p95 and 66.7 ms p99 targets. The additional private-memory growth was
  54,840 KiB p95 and 54,916 KiB maximum, below the 65,536 KiB budget.
  All 60 exact saved-byte checks passed. In matched profiles with wallpaperd
  and its sound-visualizer active, pointer-drag p95 was 56.162 ms with low-latency
  presentation and 56.585 ms with FIFO, so editor presentation under that
  background workload still misses the p95 target. The 0.423 ms difference
  does not establish a useful policy benefit, and toolkit windows retain FIFO
  by default. A later wallpaperd-active 30-run profile after partial text
  atlas uploads measured pointer-drag-to-present p95/p99 of 47.965/48.848 ms.
  That run recorded an extreme source-bidi delay and a next-window p99 gate
  failure. The user clarified that the suspected callback problem was
  accidental, so it is not a clean overall acceptance run or evidence of a
  Hyprland defect; repeat it before treating the pointer result as release-gate
  evidence. Wayland clipboard
  profiles passed exact 30-run round trips for
  4 KiB and 1 MiB paste payloads, plus exact 256 MiB Copy/Cut readbacks.
  Broader file-shape and hardware coverage, physical input, and clipboard
  payloads beyond these profiles remain follow-up work.
  See the
  [large-document design and profile](../plainroot-docs/plainroot-editor-large-document-design.md)
  for measurements and remaining acceptance gates.

The text area owns interactive cursor movement and selection. Line numbers are
available from Edit → View and are hidden by default. The C++ document
model owns file state, dirty tracking, edit history, search/replace operations,
and conflict checks. Opening uses `plainroot-core`'s bounded asynchronous UTF-8
read, so disk access does not block the application thread. Saving uses the
bounded synchronous API to replace files atomically and preserve existing
permission bits.
If the on-disk bytes changed since open, Save reports the conflict. A repeat
Save opens a confirmation dialog. Choose Overwrite to replace the file, or
press Escape to keep the modified buffer and leave the disk file intact.
While a document is open, a core file watcher also reports
external changes in the status line. Watch events are best-effort hints; the
save-time byte comparison remains the conflict check and has a small race if
another process changes the file between the check and atomic replacement.
The File menu's Reload from Disk action rereads the current file. Before
creating or opening a document, opening a folder, reloading from disk, switching
sidebar files, closing the document, or exiting, a dirty document presents
Save, Discard, and Cancel choices. Save As can finish before the requested
action continues; cancelling Save As leaves the current document open and
unchanged.
Atomic replacement creates a new inode; ownership, ACLs, extended attributes,
and hard-link relationships are not preserved. New files use the core API's
private `0600` default.

The initial UI uses the selected PlainrootDE theme and the shared Material 3
semantic roles. Open, Open Folder, and Save As use the toolkit's XDG desktop
portal file chooser. A selected folder exposes its regular files in a sidebar;
selecting a file opens it in the editor. **Edit → View → Syntax highlighting**
colors recognized source files up to 128 KiB and applies to the current
Editor session. **Edit → View → Markdown preview** opens a read-only,
scrollable snapshot for documents up to 256 KiB. It supports tables,
strikethrough, and task lists. The preview leaves the source bytes and edit
history intact and loads no external resources. The editor currently accepts only
selections with a local native path; it does not open remote portal URIs. If a
selection has no local path, the editor reports that limitation and keeps the
active document unchanged.

## Keyboard shortcuts

| Action | Shortcut |
| --- | --- |
| New | Ctrl+N |
| Open | Ctrl+O |
| Save | Ctrl+S |
| Save As | Ctrl+Shift+S |
| Undo / Redo | Ctrl+Z / Ctrl+Y |
| Find / Replace | Ctrl+F / Ctrl+H |
| Go to line | Ctrl+G |
| Cut / Copy / Paste | Ctrl+X / Ctrl+C / Ctrl+V |

Arrow keys, Ctrl+Arrow, Home, End, Page Up, Page Down, and Shift selection use
the shared text-area behavior. Tab inserts a literal tab, rendered at
four-column stops; Shift+Tab moves focus backward and Ctrl+Tab moves focus
forward. Use Edit → View → Show Line Numbers or Hide Line Numbers to control the gutter.

Text soft-wraps at the available width. Under **Edit → View → Wrap column**,
enter `0` to follow the editor width or `1`–`1000` to set a maximum column.
The column guide appears when it fits in the editor. Editor remembers the
setting for future sessions. Wrapping and resizing preserve the file bytes.

## Build and run

From `plainroot-desktop-consumers`:

```sh
just build-editor
just --set locale en run-editor
```

Open a document directly with:

```sh
just --set locale system run-editor ~/Documents/notes.txt
```

The default build includes the file-backed large-document path. The source
probe is available for development. Opening a regular file checks its size
asynchronously. Files at least 8 MiB are routed to the file-backed path before
the whole-document reader runs; smaller files continue through the normal path.
Normal opens allow files up to 256 MiB. Set `PLAINROOT_EDITOR_LARGE_DOCUMENTS=1`
to exercise the file-backed path beyond that limit for development or
`PLAINROOT_EDITOR_LARGE_DOCUMENTS=0` to use the whole-document implementation,
which has a 64 MiB limit.
The source workload suite covers 16 MiB with 400,000 short rows and 256 MiB
with 4,194,304 ordinary rows, including sparse-index accounting,
head/middle/tail reads, a middle-row edit, and an exact streamed save. These
tests do not by themselves establish interactive UI, bidi, or full-process
memory acceptance. Set
`PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1` to emit open, navigation, edit, and
save timing samples to stderr while profiling the file-backed editor. To run a
repeatable real-window interaction profile, also set
`PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_INTERACTIONS=1000`. After indexing,
the editor alternates navigation and inserted-text actions across the beginning,
middle, and end of the file, reports per-action p50/p95/p99 timings to stderr,
then exits. The inserted text is never saved to or written into the source file.
This measures request-to-widget-sync or edit-completion time; it does not
measure compositor presentation latency. Use an ordinary many-line fixture
with more than 16 lines.
For an opt-in action-to-presented-frame measurement, also set
`PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PRESENTATIONS=1` and run inside the
nested `just debug-session`. When the compositor advertises
`wp_presentation`, the profile logs the baseline and presented frame sequences
and action-to-presentation percentiles. It also reports the time from a large
file-open request and first viewport sync to the first presented viewport.
Set `PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_EXIT_AFTER_FIRST_VIEW=1` to close
the editor after that first presented viewport, which is useful for repeated
open measurements. Set `PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN=1` when
profiling a command-line file so the window's first frame is presented before
the open timer starts. Run
`just measure-large-document-first-view FILE 4 immediate` and
`just measure-large-document-first-view FILE 4 deferred` to collect
repeated-open samples in isolated nested Hyprland sessions. The recipe accepts
positional arguments in this order: fixture, run count, open mode, and optional
profile directory. Immediate mode starts opening the file before the first
frame; deferred mode waits for the window-ready callback and a 500 ms settling
interval before starting the open timer. Both modes report the same
open-to-presented and viewport-sync measurements, with the mode recorded in
`samples.tsv`. The default is deferred. The runner verifies its isolated
debug-session identity and exits only that nested Hyprland instance after the
profile completes.
Raw logs and percentiles are written under `build/large-document-measurements/`.
It requires `fincore` and a writable fixture so page-cache residency can be
verified; warm-cache runs must be fully resident before each open. Set
`PLAINROOT_FIRST_VIEW_CACHE_MODE=cold` to evict the fixture with
`POSIX_FADV_DONTNEED` and require zero resident bytes before each open. Separate
output directories are used for each cache and open-mode profile. Set
`PLAINROOT_FIRST_VIEW_CACHE_MODE=alternating` with an even sample count to
interleave warm and cold runs in balanced order.
To profile the staged install instead of the workspace build, set
`PLAINROOT_EDITOR_BINARY=.stage/usr/bin/plainroot-editor`. The selected binary
path is recorded in `samples.tsv`. Both first-view and long-line profile
scripts inspect the selected editor's `libplainroot-*` dependencies and write
their resolved paths to `runtime-libraries.txt`. Workspace-binary profiles
prepend the needed workspace build directories, so a shell inherited from the
staged session does not silently substitute staged copies of libraries that
were just rebuilt. Staged-binary profiles prepend `.stage/usr/lib` and verify
that all Plainroot libraries resolve from the staged prefix.
`PLAINROOT_PROFILE_RENDER=1` adds
per-frame renderer-worker queue and render-duration fields. This development
driver invokes editor actions programmatically; it does not measure physical
keyboard dispatch. Compositors without presentation feedback continue to
report model/viewport timings only.
Add `PLAINROOT_PROFILE_RENDER_STAGES=1` to record the Vulkan device and detailed
per-frame render stages, including `vkQueuePresentKHR` call time.
Toolkit profiles use FIFO by default. To compare low-latency presentation, set
`PLAINROOT_PROFILE_RENDER_PRESENT_MODE=mailbox` alongside
`PLAINROOT_PROFILE_RENDER_STAGES=1`; the renderer logs the selected mode and
swapchain image count. Compare against a FIFO run on the same compositor and
fixture. The MAILBOX policy remains a profile option until presented-frame
measurements show a benefit.
By default each profile edit inserts one byte. Set
`PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_EDIT_BYTES` to a value from 1 to 4096
to measure larger edit payloads. For payloads larger than one byte, the driver
uses distinct rows spaced across the head, middle, and tail regions, keeping
each edited row within the prototype's 6 KiB per-line limit.
For an ASCII fixture containing one long logical line, the profile instead
seeks to three byte offsets and alternates each seek with a same-size
replacement in the visible window. Replacements alternate on repeated visits,
and the profile checks the resulting viewport text for every edit. It then
saves to a separate file and compares every byte against the original fixture
with the expected replacements.
Generate the reference 256 MiB fixture with
`python3 scripts/generate-large-document-workloads.py --output-dir FIXTURES --sustained-single-line-only`.
Set `PLAINROOT_PROFILE_RENDER=1` and `PLAINROOT_PROFILE_RENDER_COMMAND_DIFF=1`
to produce `verified-edit-frames.tsv`. It matches worker-verified viewport
text to submitted command revisions and successful presentation feedback.
The reported timing ends at the first matching frame.
For a complete real-window run with an empty-editor memory baseline, use
`just measure-large-document-interactions OUTPUT_DIR FIXTURE [ACTIONS [EDIT_BYTES]]`
from `plainroot-desktop`. The recipe uses workspace-built Plainroot libraries
and launches one nested debug session. It waits for the window-ready callback,
allows a settling interval, records the empty editor's memory, then opens the
fixture. The memory comparison uses only process samples at or after the open
request, while `process-memory.summary.tsv` retains the full launch-to-exit
trace. The runner checks all requested navigation and edit actions, logs
retained editor capacities after the actions, verifies that the source fixture
is unchanged, then exits the nested session it started. It reports sampled
latency and each target comparison in `interaction-latency.tsv`. The
`profile-status.txt` file indicates whether the workload completed and
its correctness checks passed.
It also reports sampled
private-memory growth against a 64 MiB budget; one run is diagnostic and does
not replace the repeated release-acceptance matrix. The defaults are 1,000
actions, 4,096-byte edits, a 500 ms settling interval, and a 25 ms memory
sampling interval. Set `PLAINROOT_EDITOR_PROFILE_DEFER_INITIAL_OPEN_MS` or
`PLAINROOT_EDITOR_MEMORY_SAMPLE_INTERVAL_MS` to adjust those intervals. When
Wayland presentation feedback is available, the profile also checks that the
first empty-window frame was presented before opening the fixture.
To profile an edit while an appended viewport is pending, also set
`PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PENDING_VIEW_EDIT=1`. The real-window
driver moves past the indexed oversized first row, then edits a visible row as
soon as the following partial page has an append pending while indexing is
still in progress. It verifies that the updated row reaches the UI. Generate
the matching fixture with
`scripts/generate-large-document-workloads.py --output-dir DIR --pending-append-mib 8`;
this creates an 8 MiB oversized first row followed by 14 editable rows. The
profile seeks to those rows and verifies an edit while the incomplete final
viewport has an append request pending. This state-validation mode inserts
two profile-only 75 ms worker pauses so the pending states are observable; its
operation timings are not acceptance measurements for normal runtime.
By default the driver edits the first non-placeholder row; set
`PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PENDING_VIEW_EDIT_ROW` to a 1-based
editable row number (up to 64) to exercise another row in the viewport.
To profile retained editor history in the real window, set
`PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_HISTORY_EDITS` to a count from 1 to
5000. The driver inserts the configured edit payload that many times, undoes
all edits, then redoes them. It logs tracked memory after each phase and leaves
the window open after redo. The memory runner records process RSS/PSS/private
memory and high-water RSS before edits, after edits, after undo, and after redo,
alongside tracked editor capacities. This mode takes precedence over the other
interaction drivers.
Set `PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_HISTORY_PATTERN=mixed` to cycle
through one-byte insertion, replacement, and deletion at the active viewport
caret. Mixed mode requires an operation count divisible by three and verifies
that the viewport text and source size return to their initial values after
edit, undo, and redo. This profile exercises repeated history changes at one
visible location; the separate model regression covers edits across distant
document regions.
To exercise navigation across a long line through the text area's key-event
dispatcher in an isolated nested Hyprland session, set
`PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS=1`. This profile opens an
oversized-line placeholder, presses Enter to materialize a 6 KiB window, moves
forward and backward across window boundaries using the physical arrow that
matches each edge's resolved bidi direction, then checks that Enter and
Shift+Enter cannot split the physical line. It exits the editor
afterward. Close the remaining nested debug session with Alt+Super+Shift+Q.
The profile uses the current toolkit content bounds and explicitly focuses the
text area before injecting synthetic key events. It measures UI dispatch, not
physical keyboard input. To also wait for compositor presentation feedback,
enable `PLAINROOT_LINE_WINDOW_PROFILE_REQUIRE_PRESENTATIONS=1`; those timings
still start from synthetic UI actions. The profile runner creates both the
oversized-line fixture and the Save As conflict target required by its checks.
For one 16 MiB mixed-script run that waits for source-bidi analysis and records
presented frames, run from the workspace root:

```sh
profile_dir="build/large-document-measurements/line-window-profile-$(date -u +%Y%m%dT%H%M%SZ)"
PLAINROOT_LINE_WINDOW_PROFILE_RUNS=1 \
PLAINROOT_LINE_WINDOW_PROFILE_MIB=16 \
PLAINROOT_LINE_WINDOW_PROFILE_MIXED_SCRIPT=1 \
PLAINROOT_LINE_WINDOW_PROFILE_REQUIRE_SOURCE_BIDI=1 \
PLAINROOT_LINE_WINDOW_PROFILE_REQUIRE_PRESENTATIONS=1 \
PLAINROOT_LINE_WINDOW_PROFILE_DIR="$profile_dir" \
  just debug-session -- ./plainroot-editor/scripts/profile-large-line-windows.sh
```

To measure the post-edit source-bidi path separately from the immediate slider
seek, also enable
`PLAINROOT_LINE_WINDOW_PROFILE_POST_EDIT_SOURCE_BIDI=1`. This requires source-
bidi validation and slider seeking. The profile first records the normal seek
latency, then waits for the selected line's source-resolved visual runs and UI
summary to install before continuing to pointer-caret input. If presentation
feedback is enabled, it also records the refined frame separately. This lets
the profile distinguish responsive fallback navigation from completion of
mixed-script shaping after edits.

To run the 30-process 256 MiB post-edit source-bidi compositor profile from the
desktop workspace root:

```sh
profile_dir="build/large-document-measurements/post-edit-source-bidi-256m-30"
state_home="$PWD/$profile_dir/debug-session-state"
mkdir -p "$state_home"
PLAINROOT_LINE_WINDOW_PROFILE_DIR="$profile_dir" \
PLAINROOT_LINE_WINDOW_PROFILE_RUNS=30 \
PLAINROOT_LINE_WINDOW_PROFILE_MIB=256 \
PLAINROOT_LINE_WINDOW_PROFILE_MIXED_SCRIPT=1 \
PLAINROOT_LINE_WINDOW_PROFILE_UNICODE_STRESS=1 \
PLAINROOT_LINE_WINDOW_PROFILE_REQUIRE_SOURCE_BIDI=1 \
PLAINROOT_LINE_WINDOW_PROFILE_POST_EDIT_SOURCE_BIDI=1 \
PLAINROOT_LINE_WINDOW_PROFILE_REQUIRE_PRESENTATIONS=1 \
PLAINROOT_LINE_WINDOW_PROFILE_WAIT_FOR_INDEX=1 \
PLAINROOT_LINE_WINDOW_PROFILE_SEEK=1 \
PLAINROOT_LINE_WINDOW_PROFILE_SEEK_INPUT=compositor \
PLAINROOT_LINE_WINDOW_PROFILE_SEEK_CARET_INPUT=compositor \
PLAINROOT_LINE_WINDOW_PROFILE_MEMORY_BASELINE=1 \
PLAINROOT_EDITOR_PROFILE_LAUNCHER="$PWD/plainroot-editor/scripts/profile-large-document-compositor-pointer-driver.sh" \
PLAINROOT_DEBUG_EXIT_SESSION_ON_APP_EXIT=1 \
XDG_STATE_HOME="$state_home" \
  just debug-session -- ./plainroot-editor/scripts/profile-large-line-windows.sh
```

The post-edit mode replaces one ASCII space with `z` instead of inserting a
byte, so the line remains within the 256 MiB source-bidi analysis bound. The
profile verifies both saved files byte-for-byte without loading either file in
memory.

For 30 fresh editor processes and nearest-rank p50/p95/p99 timings, run
`just debug-session -- ./plainroot-editor/scripts/profile-large-line-windows.sh`.
The script creates its own oversized-line fixture. Configure the run count,
fixture size, output directory, and save-memory sampling interval with
`PLAINROOT_LINE_WINDOW_PROFILE_RUNS` (default 30),
`PLAINROOT_LINE_WINDOW_PROFILE_MIB` (default 16),
`PLAINROOT_LINE_WINDOW_PROFILE_DIR` (default
`build/large-document-measurements/line-window-profile`), and
`PLAINROOT_LINE_WINDOW_MEMORY_INTERVAL_MS` (default 25 ms). The older
`PLAINROOT_LINE_WINDOW_SAVE_MEMORY_INTERVAL_MS` name remains an alias.
Set `PLAINROOT_LINE_WINDOW_PROFILE_MIXED_SCRIPT=1` to generate the long line
from a repeated valid UTF-8 Latin/Arabic pattern. This exercises mixed-script
display and bounded viewport behavior in the actual editor window while
keeping ASCII as the default profile content. Its first 6 KiB window edge now
falls between Arabic letters, so the profile chooses Left or Right from the
resolved local bidi level when traversing that edge. The separate source-bidi
regression waits for a complete line index before checking source-resolved RTL
runs. To require the real-window profile to wait for indexing and assert that
the active line's source-resolved runs reached the text-area V5 summary, also
set `PLAINROOT_LINE_WINDOW_PROFILE_REQUIRE_SOURCE_BIDI=1`; this requires mixed
script mode and allows up to five minutes for the full run on slower systems.
When the compositor-pointer driver launches each editor, it forwards the
editor's output and publishes the child PID so the memory sampler observes the
editor process rather than the launcher wrapper.
To verify early editing and continued indexing, set
`PLAINROOT_LINE_WINDOW_REQUIRE_EARLY_INDEX=1` and
`PLAINROOT_LINE_WINDOW_PROFILE_WAIT_FOR_INDEX=1`. The first setting requires
the line window to be requested before indexing finishes; the second keeps the
editor open after save/conflict checks and verifies the index reaches the exact
document byte count and line count after the edit. Set
`PLAINROOT_LINE_WINDOW_PROFILE_MEMORY_BASELINE=1` to defer opening until the
toolkit window is ready, capture the initialized empty-editor private-memory
baseline immediately before opening, and report the sampled per-document peak
delta against the provisional 64 MiB budget. When waiting for indexing, the
summary also reports final retained capacities, including the source-bidi
analysis and global visual-index caches plus visible-window navigation
metadata. Periodic process samples can still miss short-lived private-memory
peaks.

To measure pointer delivery through the nested compositor rather than the
profile's synthetic UI event, set `PLAINROOT_LINE_WINDOW_PROFILE_SEEK=1`,
`PLAINROOT_LINE_WINDOW_PROFILE_SEEK_INPUT=pointer`, and
`PLAINROOT_LINE_WINDOW_PROFILE_SEEK_CARET_INPUT=compositor`, then set
`PLAINROOT_EDITOR_PROFILE_LAUNCHER` to
`$PWD/plainroot-editor/scripts/profile-large-document-compositor-pointer-driver.sh`.
The profile keeps one virtual-pointer client connected across its editor runs
and sends click requests through a socket inside the isolated debug runtime.
It requires `just debug-session`; the helper refuses to connect to a host or
other session. This measures nested virtual-pointer input, not a physical mouse.
The test clicks inside the already loaded text window and does not validate
pointer placement in unloaded parts of a long line.

The source-bidi profile is separate: set
`PLAINROOT_LINE_WINDOW_PROFILE_REQUIRE_SOURCE_BIDI=1` with mixed-script mode.
It waits for whole-paragraph indexing before requesting the editable window,
then waits for both source-resolved bidi runs and global visual navigation
before it checks cross-window movement. Do not combine it with
`PLAINROOT_LINE_WINDOW_REQUIRE_EARLY_INDEX=1`. Its summary reports retained
memory after the global visual index reaches the editor session.

Example 256 MiB non-bidi run:

```sh
PLAINROOT_LINE_WINDOW_PROFILE_RUNS=1 \
PLAINROOT_LINE_WINDOW_PROFILE_MIB=256 \
PLAINROOT_LINE_WINDOW_PROFILE_MIXED_SCRIPT=1 \
PLAINROOT_LINE_WINDOW_REQUIRE_EARLY_INDEX=1 \
PLAINROOT_LINE_WINDOW_PROFILE_WAIT_FOR_INDEX=1 \
PLAINROOT_LINE_WINDOW_PROFILE_MEMORY_BASELINE=1 \
PLAINROOT_LINE_WINDOW_MEMORY_INTERVAL_MS=5 \
PLAINROOT_LINE_WINDOW_PROFILE_DIR=build/large-document-measurements/line-window-early-index-complete-256m \
  just debug-session -- ./plainroot-editor/scripts/profile-large-line-windows.sh
```

Set `PLAINROOT_EDITOR_BINARY` to select a different editor executable; the
profile summary records the resolved path. For a 30-run 256 MiB check against
the staged editor and libraries, run from the workspace root:

```sh
PLAINROOT_EDITOR_BINARY=.stage/usr/bin/plainroot-editor \
LD_LIBRARY_PATH="$PWD/.stage/usr/lib" \
PLAINROOT_LINE_WINDOW_PROFILE_RUNS=30 \
PLAINROOT_LINE_WINDOW_PROFILE_MIB=256 \
PLAINROOT_LINE_WINDOW_PROFILE_DIR=build/large-document-measurements/line-window-staged-256m-30 \
  just debug-session -- ./plainroot-editor/scripts/profile-large-line-windows.sh
```

For example, the five-run 256 MiB save profile is:

```sh
PLAINROOT_LINE_WINDOW_PROFILE_DIR=build/large-document-measurements/line-window-save-memory-256m \
PLAINROOT_LINE_WINDOW_PROFILE_RUNS=5 \
PLAINROOT_LINE_WINDOW_PROFILE_MIB=256 \
PLAINROOT_LINE_WINDOW_SAVE_MEMORY_INTERVAL_MS=25 \
  just debug-session -- ./plainroot-editor/scripts/profile-large-line-windows.sh
```

To collect an initial real-window observation for mixed-script bidi at the
provisional 256 MiB line target, run one isolated session profile:

```sh
PLAINROOT_LINE_WINDOW_PROFILE_RUNS=1 \
PLAINROOT_LINE_WINDOW_PROFILE_MIB=256 \
PLAINROOT_LINE_WINDOW_PROFILE_MIXED_SCRIPT=1 \
PLAINROOT_LINE_WINDOW_PROFILE_REQUIRE_SOURCE_BIDI=1 \
PLAINROOT_LINE_WINDOW_PROFILE_DIR=build/large-document-measurements/line-window-mixed-256m \
  just debug-session -- ./plainroot-editor/scripts/profile-large-line-windows.sh
```

This is a diagnostic run, not a release percentile. The mixed-script mode
retains the profile's exact save checks and process-memory sampling.

The profile checks placeholder expansion, adjacent-window navigation, its
Enter and Shift+Enter input guards, one text insertion through the focused text
area, and that undo and redo restore the expected viewport and caret. A separate
large-document regression covers bounded multiline replacement for a
cross-window selection. The profile then
exercises asynchronous Save through the editor UI and attempts Save As to a
pre-existing target, verifies that the conflict preserves the target and
retains the editable document, and follows the normal Save action to confirm
the explicit overwrite. The profile drives the existing save path directly;
the native file-chooser interaction is not measured. For each run, the script
compares both the same-path save and the overwritten target byte-for-byte with
the expected insertion in bounded 64 KiB chunks. It verifies the edited
viewport, cursor, clean state after each successful save, and the fixed 6 KiB
editable-window bound. One sampler reads process private memory and `VmHWM`
from `/proc` while each save phase is active and records a process-wide RSS,
PSS, private-memory, and `VmHWM` trace from launch through shutdown. It writes
save-phase data to `save-memory-samples.tsv`, process samples to
`lifetime-memory-samples.tsv`, and per-process maxima to
`lifetime-memory-summary.tsv`; raw per-run traces and summaries remain under
`runs/`. RSS/PSS/private values are periodic samples and can miss short-lived
peaks. `VmHWM` is the kernel's monotonically increasing RSS high-water counter,
read during those samples. The profile does not measure the native file
chooser, physical input, or presented frames. It writes per-run logs under the
selected profile directory's `runs/` subdirectory, preserving other generated
measurement fixtures. Successful temporary document copies are removed;
copies are retained if a run fails.

During same-path save, conflict, and overwrite, the profile posts a toolkit
refresh callback every 25 ms and records callback-to-refresh latency. This
checks that asynchronous file work leaves the event loop responsive; it is not
a physical input-to-presented-frame measurement.

The `just measure-large-document-memory` runner also records process-wide
memory from editor launch through indexing and any configured history edits.
Its `samples.tsv`
contains sampled lifetime RSS/PSS/private maxima and `VmHWM`, plus sample count,
interval, and duration. `summary.txt` reports absolute maxima and
same-numbered empty-editor paired deltas. Set
`PLAINROOT_MEMORY_SAMPLE_INTERVAL_MS` to change its default 25 ms interval.
Periodic RSS/PSS/private samples may miss brief transients; the summary labels
them as sampled peaks. The line-window UI profile above records through its
same-path save and explicit overwrite phases.

To profile interactive search cancellation, set
`PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_SEARCH_CANCELS` to 30 (or another
count up to 100). After indexing, the editor opens Find, runs a sentinel
query, and activates Cancel Search after 16 MiB of progress. It repeats the
search through the same button callbacks and reports cancellation-request to
UI-completion p50/p95/p99. Run this mode by itself on a large fixture; do not
combine it with the navigation, pending-view-edit, or history drivers. Set
`PLAINROOT_PROFILE_RENDER=1` in the nested session to collect toolkit frame
submit, `wl_surface.frame` callback, and optional `wp_presentation` timestamps
alongside the editor events. Frame-callback timing is compositor-paced, not a
presentation timestamp; enable the presentation profile above to measure when
a changed frame was shown.

```sh
meson configure build/plainroot-editor -Dbuild_large_document_prototype=true
ninja -C build/plainroot-editor plainroot-editor plainroot-editor-large-document-probe
./build/plainroot-editor/plainroot-editor PATH
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1 ./build/plainroot-editor/plainroot-editor PATH
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1 \
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_INTERACTIONS=1000 \
  ./build/plainroot-editor/plainroot-editor PATH
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1 \
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_SEARCH_CANCELS=30 \
PLAINROOT_PROFILE_RENDER=1 \
  ../plainroot-desktop/scripts/debug-session.sh -- \
    ./build/plainroot-editor/plainroot-editor PATH
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1 \
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_INTERACTIONS=1000 \
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_EDIT_BYTES=4096 \
  ./build/plainroot-editor/plainroot-editor PATH
PLAINROOT_REBUILD=0 \
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE=1 \
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_INTERACTIONS=1000 \
  just run-editor PATH
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_HISTORY_EDITS=128 \
PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_EDIT_BYTES=32 \
  just measure-large-document-memory \
  build/large-document-measurements/history-memory-256m 5 \
  ./build/plainroot-editor/plainroot-editor \
  ./build/large-document-measurements/fixtures/ordinary-many-lines.txt
./build/plainroot-editor/plainroot-editor-large-document-probe FILE [FIRST_LINE [COUNT]] [--history-demo BYTES]
./build/plainroot-editor/plainroot-editor-large-document-probe FILE [FIRST_LINE [COUNT]] --edit-demo
./build/plainroot-editor/plainroot-editor-large-document-probe FILE --search-benchmark SAMPLES
./build/plainroot-editor/plainroot-editor-large-document-probe FILE --save-benchmark NEW_OUTPUT
```

For history profiles, the output directory also contains
`history-samples.tsv` and `history-summary.txt`, including per-phase process
memory, same-process deltas from before editing, and paired empty-editor
deltas. The regular `samples.tsv` and `summary.txt` retain the open/index
measurements and tracked capacities.

The save benchmark refuses an output path that already exists, streams the
document through the editor's atomic save path, compares source and output in
bounded chunks, and reports elapsed time and process RSS.
The source benchmark also reports retained sparse-index, piece-table, and
history capacities after the worker stops; those figures do not include the
toolkit window or graphics memory.

The large-document test suite includes a 256 MiB single-line fixture.
It checks that the first placeholder is available before indexing completes,
the completed index reports the exact line length without retaining its text,
then requests a middle window, inserts one byte, and streams the edited file to
a new target. The test compares every saved byte and verifies that the edit
does not rescan the physical line. It does not measure toolkit presentation
latency or full-process memory.

The large-document editor renders at most 16 rows, with up to 6 KiB of text per
row. An oversized row starts as an ellipsis placeholder; Enter opens a UTF-8-safe
window of up to 6 KiB. Left or Right at a window boundary loads the previous
or next overlapping window. Shift+Left and Shift+Right can extend a selection
across those windows while retaining its document-level anchor. Only the
visible part of that selection is shown. Backspace, Delete, text input, and
paste can replace a cross-window selection when both endpoints remain within
the same indexed oversized physical line. Replacement text may contain LF, CR,
or CRLF line breaks; the editor splits the row and repairs its bounded metadata
without rescanning the oversized row. Ctrl+A selects the whole document while
highlighting only the current bounded viewport; Delete, Backspace, text input,
Enter, and paste (up to the 1 MiB edit-operation bound) can replace that
document-wide range through the editor's source.
Home and End move to the current window's boundaries. Pointer selection
remains within the visible text. Copy and cut can stream selected off-screen
bytes to the clipboard without assembling the selection in memory. While the
selection is being prepared, a Cancel button appears beside the status text;
Escape also cancels while the text area has focus, and Ctrl+Tab moves keyboard
focus to the Cancel button. Cancelled or incomplete
streams are never registered with the toolkit clipboard. Cut removes the
selection only after the toolkit accepts clipboard ownership. One clipboard
preparation can run at a time across open documents; cancellation ends when
the completed file-backed selection is handed to the toolkit. Pointer
selection across windows and edits spanning physical lines remain unavailable.
The large-document path supports bounded undo/redo and streams saves through
`plainroot-core`'s atomic writer. A
best-effort file-version stamp detects ordinary in-place edits and replaced
save targets. A conflict requires an explicit overwrite confirmation; changes
to the opened source object itself block saving until it is reopened. The
close prompt can still discard edits to that unavailable snapshot and release
the document. Save As
to a path that was absent at the start uses core's atomic no-replace commit,
so a file created during the save is preserved. Overwriting an existing
destination still has a small check/replace race with another writer. Find
Next, Replace Current, and Revert are available in the file-backed editor.
Large-file search reports progress and can be cancelled from its dialog.
Replace All, crash recovery drafts, and editing inside placeholder rows remain
unavailable.
Set `PLAINROOT_EDITOR_LARGE_DOCUMENTS=0` to disable the file-backed path and
use the whole-document implementation, which accepts files up to 64 MiB.

To verify that a separate Wayland client can receive a full-document Copy or
Cut, run `just measure-large-document-clipboard copy FIXTURE [PROFILE_DIR]` or
`just measure-large-document-clipboard cut FIXTURE [PROFILE_DIR]` from the
workspace root. The profile opens a private working copy in the nested debug
session, uses an isolated clipboard sentinel, reads the editor's offer with
`wl-paste`, and compares every byte with the fixture. Cut also saves the
working copy and verifies it is empty. Samples, logs, memory data, the
clipboard payload, and the runtime-library manifest remain in the profile
directory. The runner exits only its own nested Hyprland instance.

To exercise paste through the real Wayland clipboard and toolkit key path, run
`just measure-large-document-paste FIXTURE [PASTE_BYTES [PROFILE_DIR [MODE]]]`.
The profile publishes the payload with `wl-copy`, verifies it with `wl-paste`,
routes keyboard input through the isolated compositor, saves the result, and
compares exact bytes. Payloads can be 1 byte through the editor's
1 MiB edit-operation limit. The default `replace-all` mode selects the whole
document before pasting. `append-eof` navigates to the last indexed line, moves
the caret to its end, and verifies the saved output is the fixture plus the
payload; for example:
`just measure-large-document-paste FIXTURE 1048576 PROFILE_DIR append-eof`.
The profile also supports a single very long line for payloads that keep the
edited line within its supported bound: it opens the first bounded line
window, seeks to the end with Ctrl+End, and verifies the append. It reports
compositor-key-to-viewport-sync latency and sampled process memory against an
empty-editor baseline. Use a disposable fixture. These profiles do not measure
physical keyboard input or presentation latency.

The probe keeps its original bytes file-backed, stores inserted data in a
bounded piece-table arena, applies revision-checked byte-range edits, updates
the exact line count around each replacement, and supports bounded undo/redo.
Its worker can also stream an edited snapshot to a Save As destination through
core's atomic writer, preserving the original BOM and line-ending bytes. The
standalone source probe rejects stale save revisions. The editor uses the same
source and session code and reports conflicts for
changed save targets, but the metadata check is best-effort and is not an
atomic compare-and-replace operation.
`--edit-demo` inserts at
the beginning and end, undoes and reapplies both changes, then requests the
edited viewport. After an edit, the probe repairs the sparse index between
nearby anchors and rebases unaffected suffix metadata instead of rescanning the
full source. Piece, edit, history, line, request, and index limits remain
experimental and do not prove the proposed total per-document memory budget.
See the
[large-document design note](https://github.com/LineageWorks/plainroot-docs/blob/main/plainroot-editor-large-document-design.md)
for its scope and unresolved work. The independent `--history-demo` option
continues to illustrate payload-based history accounting. Profile durations
end at widget sync or worker completion; they do not measure compositor frame
presentation.

Supported locale values are `system`, `en`, `de`, `ru`, `ar`, and `he`. The
editor is included in the `plainroot-desktop` workspace as an application
submodule. Workspace builds, tests, and staging include it; its standalone
build script remains available when using an adjacent desktop workspace.

## Localization

The application ships English source strings and German, Russian, Arabic, and
Hebrew catalogs. Layout direction follows the selected language.

## License

Plainroot Editor is licensed under GPL-3.0-or-later.
