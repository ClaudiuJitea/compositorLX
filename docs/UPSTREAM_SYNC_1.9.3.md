# CompositorLX 0.9.3 port audit

Reference: upstream Compositor `4ffa040` ("Publish update feed for Compositor 1.9.3", 2026-12-09); `f61d552` is the 1.9.3 version bump. Previous Linux baseline: `ff42e5d` (1.7.6). The range has 59 commits and covers every macOS release from 1.8.0 to 1.9.3 (1.8.0, 1.8.1, 1.8.2, 1.8.3, 1.9, 1.9.1, 1.9.2, 1.9.3). CompositorLX goes from 0.7.6.4 to 0.9.3 (Mac major − 1).

Every commit's diff was read in the local clone (`git -C Compositor log ff42e5d..4ffa040`), along with the eight appcast entries. 36 000 of the range's 41 000 added lines are libwebp's vendored encoder (`29968be`); LX links the system libwebp instead.

`scripts/sync-kernels.sh` reports drift in `BrushPixels.c` and `BrushPixels.h` (the Pencil's paper grain, `70d61be`); everything else is in sync.

## What changed upstream

| Mac commits | Change | Classification |
| --- | --- | --- |
| `77b8ffc`, `102737f`, `539dd4c`, `f140d6b`, `bb4d3ff`, `5634969`, `92f7430`, `b869f87` | MCP control: `compositor-mcp`, a stdio MCP server, hands each tool call to the running app (30 tools: projects, layers, text, shapes, adjustments with kind-specific settings, masks, selection, brush, GIF, undo, preview, export, save); Settings › General turns it on and connects ChatGPT, Claude and Claude Code | In scope (`compositor-lx --mcp` + local socket, see 1) |
| `77b8ffc`, `d1c7983`, `b44377b`, `a16222a`, `ed99718` | A Settings window (General, Shortcuts, Updates); Appearance Auto / Dark / Light | In scope (LX's View › Theme stays; Settings gains the same choice plus Ubuntu) |
| `d1c7983`, `b44377b`, `a0a0ec3`, `2a01d05`, `0ab2c49`, `a16222a`, `89b1fad` | Panel title bars centered, panel colors unified, Grid Settings floats, Light mode: lighter canvas surround (0.86), editor 0.94, rulers 0.90, checkerboard 0.85/0.92, graphs on a faint gray with dark marks, Curves channels on pale tints, outlined white slider ends and Levels' white triangle; Amber added then removed | In scope where LX paints it; AppKit title-bar mechanics Mac-only |
| `d1c7983` | Color picker: a sample refreshes every field, the one being typed in kept | In scope (check LX picker) |
| `37ff76d`, `b7153e5` | Curves colors each channel's curve, shows changed color channels behind RGB, color channel graph runs from its color to its opposite; Reset all on RGB | In scope |
| `48bc310` | PSD export holds about one copy of its pixels | In scope (LX PSDWriter memory) |
| `1747d98` | Transform bar: Scale field wide enough for two decimals | In scope |
| `29968be` | Export As › WebP: lossy with Quality, lossless at 100%, alpha kept, 16 383 px limit | In scope (system libwebp) |
| `ebeff47` | 16-bit PSD import (layers 16-bit, masks and CMYK 8-bit), ZIP and ZIP-with-prediction channels; import errors show one OK | In scope (zlib); single OK already true in LX |
| `26b7153` | Keyboard Shortcuts: Hide Others row; a search hides empty groups | Search part in scope; Hide/Hide Others Mac-only (no app hiding on Linux) |
| `44caddc`, `6862bfa` | Test fixes for CI | Mac-only |
| `70d61be`, `c045cf4`, `2684023` | Brush › Airbrush / Pen / Pencil. Pen: tapered ink with a mouse, thinner when quick, pressure width with a pen. Pencil: graphite through paper grain, builds up, firm broad edge, no blot at the ends | In scope (kernel sync + CPU stroke) |
| `bae2e81` | Fill as a layer effect (fades pixels, keeps effects); PSD layer effects import (`lfx2`/`lmfx`) with notes; descriptor `bool` read as its value; format 24 | In scope |
| `0a087ff` | Effects follow a dragged slider (a running preview finishes and shows) | In scope (check LX effect preview path) |
| `5573817`, `5e5e877` | Color/filter previews on a layer with effects make the effects from the preview; no flash on OK | In scope |
| `89c3a26` | A layer effect's panel is one undo step ("Add/Edit <effect>"); Cancel records nothing | Mostly already LX (one step on OK); undo name to match |
| `bf3ff57` | The close prompt names an opened image as its tab does | In scope |
| `93a96fa` | Liquify steps every 0.8% of the brush (was 2.5%) | In scope |
| `7a14da4` | Smudge/Liquify release copies the result over the area reached | In scope (LX commit path) |
| `76dca78`, `675efd1` | Up/Down step every numeric panel field, Shift by ten; filter fields by 1 (0.1 / 0.01 on narrow ranges) | In scope |
| `f14d7b7` | A Shift brush stroke ends on its line | In scope |
| `962d78f` | Crosshair while placing Volumetric Light's light, RGB Split's center, Progressive Blur's line | In scope |
| `d220042`, `d98a747` | A filter's and Hue/Saturation's panel have their own undo (Ctrl+Z / Ctrl+Shift+Z, a drag at a time) | In scope |
| Version bumps, appcasts, Sparkle, entitlements, Xcode project | | Mac-only |

## Plan and what was done, per change

### 1. MCP control (`77b8ffc`, `102737f`, `539dd4c`, `f140d6b`, `bb4d3ff`, `5634969`, `92f7430`, `b869f87`)
- Mac: `CompositorMCP/main.swift`, `EditorAutomation.swift`, `MCPConnect.swift`, `CompositorSettingsView.swift`, `docs/mcp.md`.
- LX: `src/ui/McpCompanion.{h,cpp}` (stdio JSON-RPC, the 30 tools and their schemas, argument and path checks, protocol versions, instructions text, all as macOS); `src/ui/MainWindowMcp.cpp` (the editor's side: `QLocalServer` in `$XDG_RUNTIME_DIR`, user-only socket plus an `SO_PEERCRED` check, the first-use "Allow MCP control?" prompt, each tool through `EditorSession` in the undo history, tab IDs, busy refusals while a panel is open); `src/ui/McpConnect.{h,cpp}`; `src/ui/SettingsDialog.cpp`; `src/main.cpp` (`--mcp` runs the companion without a window); `docs/mcp.md`.
- Technique: macOS's companion opens a private request folder in its sandboxed app. LX isn't sandboxed, so the companion is the app's own executable with `--mcp` (the AppImage path when run from one), and talks to the running editor over a socket, starting it if none answers. Exports and copies are linked into place (`link(2)`) so they never replace a file, as macOS copies "never over anything". `run_command` runs after the reply, so a panel it opens doesn't hold the answer. `get_project` shows adjustments completed to the Mac shape (`completedAdjustmentJson`, mac `populated`); `set_adjustment` deep-merges and validates with the reader's own rules.
- Tests: `mcp_tests` (11): tool count and schemas, protocol handshake, notifications, unknown methods, argument and path refusals before the editor sees them, the prompt asked once and remembered, a full run through the window (new_project, add_layer, a pen brush_stroke that puts the person's brush back, add_text, add_shape, edit_layer as one "Edit Layer" step, Sharpen settings shown, merged and refused when out of range, a rectangle selection, preview, undo, export_png and save_project_copy refusing an existing file, tab switching, list_commands and run_command), and the ported `MCPConnectTests` (TOML add/remove round trip, other servers kept, backup kept, Claude's JSON, `isClaude`). Also checked end to end: the real `compositor-lx --mcp` talking to a running editor, and starting one when none was running.

### 2. Settings (`77b8ffc`, `d1c7983`, `b44377b`, `a16222a`, `ed99718`)
- LX: Edit › Settings… (Ctrl+, , which the shortcut checker already kept free and now names "Settings"). General: Appearance (Dark, Light, Ubuntu, System, kept in step with View › Theme), Allow MCP control, Add Compositor to your AI app. Shortcuts: the Keyboard Shortcuts editor in the window. Updates: installed version, Check for Updates…, View GitHub Releases. Checked in the app (`docs/screenshots/mcp-settings.jpg`).

### 3. Pen and Pencil (`70d61be`, `c045cf4`, `2684023`)
- Kernels synced (`BrushPixels.c/.h`: `pencil_tooth`, `pencil_through_tooth`). `EditorSession` gains `BrushKind` with `layPenPieces`, `layPencil`, `advanceShapedBrush`, `flushShapedBrush`; the Pencil's grain is anchored to the canvas. Brush options: kind menu, per-kind sizes (Pen 6, Pencil 4), Hardness and Anti-alias only for the Airbrush.
- Tests: the 8 `BrushKindTests` in `upstream193_tests`.

### 4. Fill effect, PSD effects, format 24 (`bae2e81`)
- `FillEffect` in `LayerEffects` (listed first, as on macOS); the renderer fades the pixels and keeps interior effects at full strength (8-bit and deep paths); Effects panel Fill page; reader gate (fill needs 24), writer emits 24 only with a fill; `PSDEffects::parse`, a port of `PSDEffects.swift` with its notes; descriptor `bool` reads its value; global angle from resource 1037.
- Tests: the `FillEffectTests` values (0%, 50%, interior effects kept, deep, hidden fill, save and reopen, adding starts at 0%), `photoshopEffectsComeAcross`. Version tests updated to 1–24 and 27; 27 still can't carry a movie or a fill (read as 17).

### 5. Smaller items
| Mac | LX | Check |
| --- | --- | --- |
| `29968be` WebP export | `ImageExporter::webp` on the system libwebp; Export As › WebP with the shared Quality, lossless at 100%, alpha kept, 16 383 px limit message | 3 tests |
| `ebeff47` 16-bit and ZIP PSD | `inflatePlane`, 16-bit layers to RGBA64, masks and CMYK reduced to 8-bit, 16-bit flat composite; new error texts | 3 tests; old depth tests updated (32-bit still refused) |
| `48bc310` PSD export memory | layer records written in place, channels released as they go, composite flattened last | byte-identical output, peak measured below |
| `37ff76d`, `b7153e5` Curves | channel colors (dark and light sets), color channel wash, changed channels behind RGB, Reset all / Reset curve | `ui_snapshot` (RGB, dark and light); the color channels built, not rendered |
| `a0a0ec3`, `2a01d05`, `0ab2c49`, `89b1fad` light mode | graph well, grid, curve and luminance colors, checkerboard, surround, Levels border and white triangle | `ui_snapshot` light |
| `d1c7983` color picker | a canvas sample refreshes every field, the Hex field being typed in too | built; not clicked through |
| `d220042`, `d98a747` panel undo | `PanelUndo`: Ctrl+Z / Ctrl+Shift+Z in a filter's or Hue/Saturation's panel, a mouse press or typed value at a time; attached by `runFloatingDialog`, left out where macOS leaves it out (Curves, Levels, Color Range, Layer Effects, Remove Background) | `aFilterPanelUndoesItsSettingsAChangeAtATime` |
| `76dca78`, `675efd1` arrow stepping | app-wide Shift+arrow by ten; filter fields step 1, 0.1 or 0.01 by their range | built; not clicked through |
| `962d78f` crosshair | a crosshair while placing Volumetric Light's light (LX's RGB Split and Progressive Blur take fields, so they don't place points) | built; not clicked through |
| `bf3ff57` close prompt | an unsaved opened image is named as its tab | built; not clicked through |
| `93a96fa` Liquify | spacing 1.6% of the radius (0.8% of the brush) | existing smudge tests |
| `89c3a26` effect undo names | "Add Fill", "Edit Stroke"… (one step on OK was already LX's) | built; the Fill panel seen in `readme_shots` |
| `7a14da4`, `f14d7b7`, `1747d98` | already LX: warp edits the layer in place; a Shift stroke adds no point at release; Scale is 105 px wide | read and confirmed |
| `26b7153` shortcut search | already LX: a search hides empty groups | read and confirmed |
| `0a087ff`, `5573817`, `5e5e877` effects with previews | already LX: a preview is drawn into the layer and effects render from it synchronously, so they follow a drag, are made from the preview and don't flash on OK | read and confirmed |

## Linux differences

- **MCP transport.** A local socket instead of file-opens into a sandbox, and the app's own executable with `--mcp` instead of a second program. Tools, arguments, errors and replies are macOS's.
- **Connecting AI apps.** ChatGPT on Linux is the Codex app or CLI, which reads `~/.codex/config.toml` as on macOS. Claude on Linux reads MCP servers from `claude_desktop_config.json`, so Connect writes there and Disconnect removes it; macOS installs a Claude extension and turns its requests away on Disconnect. The ChatGPT entry carries `args = ["--mcp"]`.
- **Panel undo.** Fields, sliders, check boxes and menus are undone; a point placed on the canvas (Volumetric Light's light) and Hue/Saturation's spectrum handles aren't part of a step.
- **Settings.** No Sparkle: Updates checks GitHub's releases, as Help › Check for Updates does. Appearance also offers LX's Ubuntu theme. The Shortcuts page's Save and Cancel close Settings.
- **WebP.** The system libwebp (1.5 here) instead of the vendored copy; same settings, so files can differ in bytes, not in what they hold.
- **Mac-only.** Keyboard Shortcuts' Hide / Hide Others rows (Linux apps don't hide), AppKit title bars, Sparkle feeds, entitlements, CI fixes.

## GPU candidates (still on the CPU)

| Priority | Path | Why | Note |
| --- | --- | --- | --- |
| High | Layer effects, now with Fill | macOS composes effects in Metal; LX renders them on the CPU (47 ms for a stroke on 2000², 57 ms with a fill) for every preview change | Distance field (jump flooding) plus the compose as one `GpuGraph` |
| High | Brush coverage (Airbrush continuous deposition, Pencil density) | Unchanged from 0.7.6; the Pencil adds a float density per pixel that suits a compute pass | |
| Medium | 16-bit PSD channel decode and prediction | 196 ms for two 4000 × 3000 16-bit layers, single-threaded per channel | OpenMP over channels first; GPU not worth the upload |
| Low | WebP encode | libwebp is CPU-only; lossless at 4000 × 3000 takes 1.8 s | Run it off the UI thread with progress (it already is for the export) |
| Low | Rim Light, Volumetric Light, movie conversion, hardware decoding | Unchanged | See UPSTREAM_SYNC_1.7.6.md |

## Measurements

Release build, 12th Gen Intel Core i7-1265U, median of three runs.

PSD export (`48bc310`), six 4000 × 3000 layers, measured in fresh processes with the 0.7.6.4 writer and the new one, peak RSS reset just before writing:

| | ms | extra peak memory |
|---|---:|---:|
| 0.7.6.4 | 709 | 246 MB |
| 0.9.3 | 733 | 201 MB |

The output is byte-identical. Time is unchanged (within noise); the peak is 45 MB lower (about one flattened copy), since the composite is flattened after the layers are written and released.

New features (no before figure):

| Step | ms |
|---|---:|
| Effects, stroke only, 2000 × 2000 | 47 |
| Effects, stroke + Fill 30%, 2000 × 2000 | 57 |
| WebP lossy 80%, 4000 × 3000 | 469 |
| WebP lossless, 4000 × 3000 | 1789 |
| (PNG, same image, for comparison) | 253 |
| 16-bit PSD import, two 4000 × 3000 layers (274 MB file) | 196 |
| 300-point zigzag stroke at 40 px: Airbrush / Pen / Pencil | 78 / 137 / 232 |

## Verification

- Release build; `ctest`: 37 of 37 suites pass, including `upstream193_tests` (24 cases) and the new `mcp_tests` (11).
- `scripts/ci-gpu-tests.sh`: the six GPU suites pass on lavapipe and with forced staging. The Khronos validation layer isn't installed on this machine, so that pass was skipped. No Vulkan code changed in this release; the GPU suites also ran on the Intel GPU inside `ctest`.
- Items marked "built; not clicked through" compile into the release and sit on code paths the suite exercises, but weren't operated by hand: there's no input automation on this Wayland desktop.
- The app run offscreen through `readme_shots --0.9.3` (Fill panel and effect, Settings, a sketch drawn through MCP), and `compositor-lx --mcp` driven against a running editor.
- The AppImage and .deb: see the release notes for the smoke test.
