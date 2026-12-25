# CompositorLX 1.2.1 port audit

Reference: upstream Compositor `bc83bd5` ("Compositor 2.2.1"). Previous Linux baseline: `4ffa040` (1.9.3). The range has 49 commits and covers macOS 1.9.4, 1.9.5, 2.0, 2.1, 2.1.1, 2.2 and 2.2.1. CompositorLX goes from 0.9.3.1 to 1.2.1 (Mac major − 1).

This is also the one place that lists what still differs from the Mac (see [Linux differences](#linux-differences)) and what still runs only on the CPU ([GPU candidates](#gpu-candidates-still-on-the-cpu)), for every release so far. It replaces the records of the 1.5.3, 1.5.5, 1.5.6, 1.5.8, 1.7.0 and 1.7.6 syncs, which stay in git history. The [1.9.3 record](UPSTREAM_SYNC_1.9.3.md) holds the last full audit of every Mac feature.

## What changed upstream, and where it is in LX

| Mac commits | Change | LX |
| --- | --- | --- |
| `a293d19`, `50e59d1` | Move tool › Warp: a mesh with pinned points and Bézier handles, falloff and smooth dragging | `src/rendering/WarpMesh.*`, `src/ui/CanvasWarp.cpp`, shared kernel `MeshRaster.c` |
| `c05ab55`, `57dd1e7` | Crop tool › ratio menu › Perspective: straightens what four corners enclose | `src/core/PerspectiveCrop.*`, `src/ui/CanvasPerspectiveCrop.cpp` |
| `c3b8e51` | Filter › Pixelate, on the canvas's grid | `src/rendering/Pixelate.*` |
| `94f2194` | Filter › Retro Print: halftone dots, ink wear, grain, glow | `src/rendering/RetroPrint.*` |
| `5a76799` | Bloom / Glow gains a brightness Threshold, saved with adjustment layers (project format 25) | `RasterOperations`, `GpuOperations::appendThresholdBloom`, reader and writer |
| `cffb497`, `cdc9dd7` | Faster Content-Aware Fill and healing; canvas extensions blend at the picture's edge; textures continue; areas to leave out (exclusions) | Shared kernels `EdgeFill.c`, `PatchPixels.c`, `HealPixels.c` (they replace LX's own `ContentFill.c`), `EditorSession` |
| `6257427`, `64164e2` | Settings › Filters: hide filters from the menus; Search Commands still finds them | `src/ui/FilterMenuSettings.*` |
| `3bebd30`, `2cfeb1c` | Camera Raw presets: save, apply, rename, delete | `src/core/CameraRawPresets.*`, `src/ui/CameraRawPresetMenu.*` |
| `3342ccf` | Camera Raw runs once on a 16-bit layer instead of ten times at 8 bits | `CameraRawKernels.h`, compiled for both depths |
| `39fcf80` | Camera Raw's R, G and B follow the pointer whatever the tool | `CameraRawDialog` |
| `9cdaade`, `77dc8cb` | A document with a movie layer exports as a MOV with its sound; Export As's Background swatch | `src/io/MovieExporter.*` (FFmpeg), Export As |
| `5aa5fd5` | MCP `import_media` develops RAW files without a dialog | `McpCompanion`, `MainWindowMcp` ([mcp.md](mcp.md#unattended-raw-import)) |
| `b0600b9` | MCP: a refused request is answered with the reason; a timeout says whether the request was picked up | `McpCompanion`, `MainWindowMcp`. The Mac's temporary-file fix has no counterpart: LX answers over a socket |
| `f9f75f0` | RAW import doesn't freeze the window | `RawDevelopDialog`, `RawImporter` |
| `7ac2622`, `36e99fe`, `d56906e` | Layers copied to another project keep their place, measured from the canvas's center; dropped images are centered on the canvas | `EditorSession`, `MainWindow::copyLayersToTab` |
| `051a6e2`, `a6b56d1` | Movie layers stay movies when copied and through Crop, Canvas Size, Trim and Image Size; playback starts sooner | `EditorSessionMovie.cpp`, `MovieTimeline` |
| `fb8c7fb` | Undo may hold an eighth of the computer's memory (512 MB at least), up to 100 steps | `DocumentHistory` |
| `b8bee01` | Faster editing, saving, opening and copying | A project's layer files, and PSD layers and channels, are read and written several at once (`src/core/ParallelWork.h`). The Mac's SwiftUI view changes have no counterpart |
| `3ceab24` | Solid canvas edges stay solid under blur adjustment layers, as under the filters | CPU and GPU blurs (`pastEdges`, `appendExtended`) |
| `ececdf6` | A project is centered from its first frame | `CanvasWidget::fitOpened` |
| `16b6b76` | Tabs hold still while the window is resized | Already so in LX (Qt lays the tab bar out in one pass) |
| `896d5c8` (from before this range) | CMYK pictures come in through their own profile, which the document adopts | `CMYK`, `ImageImporter`, Image › Mode |
| README pictures, version bumps, update feeds (`f112b01`, `c840861`, `b57429b`, `44cbc83`, `375ff72`, `952e853`, `22a9d26`, `e2b9831`, `8175948`, `1d06b62`, `6fe28ab`, `e966bb8`, `7ad8a38`, `79ef208`, `cabf6f4`, `2c2499e`, `56447ac`, `17e0b7f`) | | Mac-only |

The C kernels are the Mac's: `scripts/sync-kernels.sh <Compositor>` reports "kernels in sync".

## Gaps found in what was already ported

The menus, panels and defaults were compared with the Mac's again. These were wrong in 0.9.3.1 and are fixed:

- **RAW files were developed to 8 bits.** The full-size development is now a 16-bit layer, as on the Mac. The Develop sheet's preview stays 8-bit.
- **Floating panels cut labels off** in Color Balance, Exposure, Reduce Noise, Scanlines and Retro Print. Panels are now 420 px wide, and wider when their rows need it.
- **Export As** showed a file size only for some formats. It now shows every format's, from the bytes it will save, and has the Mac's rows for each format (page size, GIF loop, transparency and frames, background, profile with Load Profile…), stepped zoom and Keep Aspect Ratio.
- **Transparent GIFs** used 128 colors. They now use 255 and transparency.
- **The transform bar** applied every field when one was typed in. It now applies only that one.
- **Opened projects** were fitted before the canvas had its size.
- **RAW developing** was wrong in several ways and is rewritten (`RawColor.*`, `RawImporter.cpp`). Boost 0 made the picture gray instead of flat and neutral; the first nudge of Temperature or Tint jumped away from the camera's white balance; the as-shot tint was always 0; exposure stopped short of the slider's end; the picture was brightened by its content; and Noise Reduction turned Fujifilm X-Trans files green. Light is now worked on in linear floats: white balance through the camera's color matrix, exposure in true stops, then the tone curve. The decoded frame is kept, so a slider takes a few milliseconds instead of a new decode.
- **RGB Split's angle** was mirrored vertically, on the CPU and the GPU, and in adjustment layers. Its radial reach ignored a layer's scale.
- **Filter previews** ran at full size. As on the Mac they now use a copy of at most 2048 px (8000 for Levels and Hue/Saturation), and filters whose pattern depends on the pixel grid still preview at full size. OK works at full size, off the window's thread.
- **Autosave** could save a layer that a filter panel was only previewing.
- **Text** was rounded to whole-pixel sizes, so 13.5 px was set as 14, and hinted to the pixel grid. It is now exact and unhinted. The Mac gives every letter AppKit's `.kern`, where 0 turns pair kerning off, and spacing keeps ligatures; LX now does the same. The Size field takes fractions and Leading goes to 5000.

## Linux differences

What can't be, or isn't, the same as on the Mac.

**Look and input**
- ⌘ is Ctrl and ⌥ is Alt. Liquid Glass, AppKit's window chrome and the Mac's custom pointers are not reproduced. There are no Hide and Hide Others rows, as Linux has no app hiding.
- Settings has an Ubuntu theme the Mac doesn't.
- The Layers panel's drags are Qt's. Shape previews are drawn above the canvas. Panel undo leaves out lights placed on the canvas and Hue/Saturation's handles. The transform bar keeps X and Y fields.
- Text is shaped by HarfBuzz and drawn by FreeType through Qt, not Core Text. Sizes, line height, kerning and ligature rules follow the Mac's, but it needs the same fonts to look the same. While text is being typed, a fractional size is laid out rounded; the layer is exact. A project whose font is missing falls back to another.

**Color and filters**
- Core Image's filters are ported by formula, so a few can differ from the Mac by small amounts. Progressive Blur is a twelve-level Gaussian pyramid. Lens Effects work in 32-bit floats where the Mac uses half floats, and squeeze with an area average instead of Lanczos. A soft brush can ripple by up to 4 levels.
- HDR movies are converted to SDR with BT.2100's curves.
- CMYK uses the installed ICC profiles through LittleCMS.
- Remove Background uses U²-Net instead of Apple's Vision, which can't be shipped outside macOS. It has no special handling of hair or limbs, and it can find a different subject. IS-Net (178 MB, 1.5 GB of memory) was tried and was better on some pictures and worse on others; following the picture's edges with a guided filter left halos. Neither was kept.

**Files**
- RAW files are decoded by LibRaw, not Apple's RAW engine. Apple doesn't publish its tone curve or its camera profiles, so Boost uses a curve measured from the pictures five makers' cameras saved beside their RAW files (Sony, Canon, Nikon, Google, Apple), and colors come close to the Mac's rather than match. Noise Reduction starts at 0, where Apple's engine picks a starting point per camera. Lens correction needs a matching, installed Lensfun profile.
- PDFs come in through Poppler. Password-protected PDFs are refused.
- GIFs are encoded with giflib, whose transparency is on or off.
- Movies are read, played and written through FFmpeg and Qt Multimedia. The file sizes Export As estimates for a MOV are for this encoder.
- A movie link made on the other system needs Relink. PSD layer names are written as ASCII plus the Unicode record.
- Quick Look is Mac-only, though LX writes the preview the Mac shows.
- Two CompositorLX processes saving the same project at once is not supported.

**MCP and updates**
- MCP requests go over a local socket instead of a request folder ([mcp.md](mcp.md#linux-differences)).
- Updates are checked on GitHub Releases instead of through Sparkle.

**Not verified**
- Opening LX's projects in the Mac app, and the pictures side by side: no Mac was available. The comparisons are against the Mac's source and tests.
- A physical pressure tablet (pen input is tested with simulated events), and AMD and NVIDIA GPUs. Neither app prints, so printers don't come into it.

## GPU candidates (still on the CPU)

| Priority | Work | Note |
| --- | --- | --- |
| High | Layer effects with Fill, and the stroke's distance transform | A jump-flooding distance field and the composition in one graph |
| High | Rim Light past the GPU budget and its guided filter; Volumetric Light's scene and composition | The beams already run on the GPU |
| Medium | Brush and eraser coverage (continuous deposition, the Pencil's density) | Strokes touch only the brush's area, on all cores |
| Medium | Caching adjustment layers between edits | |
| Medium | Retro Print (only its glow uses the GPU), Pixelate | New in this sync |
| Medium | Movie frame conversion, VA-API decoding, MOV export's frames | |
| Low | Warp's mesh, Perspective Crop, Content-Aware Fill | One-off edits on shared kernels; the search in Content-Aware Fill doesn't suit the existing passes |
| Low | WebP encoding, DepthMini, PSD export's drawing | Libraries that run on the CPU |

What already runs on the GPU is in [GPU_ROLLOUT.md](GPU_ROLLOUT.md).

## Verification (2026-12-25)

- `packaging/build-packages.sh`: a clean Release build and all 42 CTest suites, then the AppImage and the `.deb`. New suites: `upstream221_tests`, `upstream221_ui_tests`, `movie_export_tests` and `filter_preview_tests`, which carry over the Mac's own tests for this range where they apply.
- `scripts/ci-gpu-tests.sh`: the six renderer suites on software Vulkan (lavapipe), also with forced staging. The same suites ran under the Khronos validation layer with synchronization checks: 0 errors.
- The packaged AppImage, driven through its MCP server: a new project, a RAW file imported without a dialog, a refused value named in the answer, and a PNG export. It bundles the x264 and x265 encoders that MOV export uses.
- The new panels, tools and Export As were looked at in the dark and light themes with `tools/UiSnapshot.cpp`.
- RAW developing was checked on six CC0 files from raw.pixls.us, beside the JPEG each camera saved. That shows how close it comes to a camera's own picture, not to Apple's engine, which needs a Mac. Mean color difference (CIE76, at 200 px):

  | | CompositorLX 1.2.1 | LibRaw's defaults |
  | --- | ---: | ---: |
  | Nikon D7200 | 2.7 | 19.5 |
  | Sony A7 III | 4.3 | 24.5 |
  | Canon 6D | 6.8 | 23.2 |
  | Pixel 4a | 8.2 | 26.8 |
  | iPhone 12 Pro | 9.0 | 9.0 |
  | Fujifilm X-T3 | 17.8 | 15.2 |

  The Fujifilm JPEG has the camera's film look and a darker rendering, which the developer doesn't imitate. On a 12-core laptop, the first 800 px preview took 0.2 to 0.9 s and a slider change 2 to 6 ms, or 9 to 18 ms with Noise Reduction on. A 24-megapixel file imported in 1 to 1.6 s (5.6 s for the X-Trans sensor).
- Other speeds were not measured again for this release.
