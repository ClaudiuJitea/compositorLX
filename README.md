<p align="center">
  <img src="packaging/icons/compositor-lx-256.png" width="112" alt="CompositorLX icon">
</p>

<h1 align="center">CompositorLX</h1>

<p align="center">
  <b>A native Linux image compositor</b> with layers, masks, movies and Photoshop-style tools.<br>
  Qt 6 port of <a href="https://github.com/robbietilton/Compositor">Compositor</a> for macOS. Free, local, and built for compositing.
</p>

<p align="center">
  <a href="https://github.com/ClaudiuJitea/compositorLX/releases"><img alt="Version" src="https://img.shields.io/badge/version-0.9.3.1-blue"></a>
  <img alt="License" src="https://img.shields.io/badge/license-MIT-5b8def">
  <img alt="Qt" src="https://img.shields.io/badge/Qt-6.5+-41CD52">
  <img alt="Platform" src="https://img.shields.io/badge/platform-Linux%20x86__64-orange">
</p>

<p align="center">
  <img src="docs/screenshots/volumetric-light.jpg" alt="CompositorLX with the Volumetric Light panel casting sunbeams through a bluebell forest" width="920">
</p>

## What's new

**0.9.3.1: a full parity audit against macOS Compositor 1.9.3.**
- **Export As › GIF plays the animation** as it will be saved, with play/pause and the file size.
- **Automatic update checks**, once a day, with what's new, Remind Me Later and Skip This Version. Turn them off in Settings › Updates.
- **Place points on the canvas**: drag RGB Split's center and Progressive Blur's line in their adjustment-layer panels.
- **Every color picker samples the canvas**: Gradient Map, Vignette, Rim Light, Volumetric Light, Dither, shapes and layer effects.
- **Expand, Contract and Feather** open a floating panel with an Amount slider.
- Fixes: MCP adjustment settings are checked and errors name the field, as on macOS; a panel's undo no longer takes Ctrl+Z from text fields; arrow keys step every panel field by macOS's amounts; Grid Settings floats.
- For agents and scripts: [writing `.comp` projects](docs/writing-comp-files.md).

**0.9.3: synced with macOS Compositor 1.9.3.**
- **MCP control.** AI apps such as ChatGPT's Codex, Claude and Claude Code can work in the editor you see: make and open projects, add layers, text and shapes, paint, adjust, mask, preview, export and save, all in the normal undo history. Turn it on in the new **Edit › Settings…** and connect each app with one click ([how it works](docs/mcp.md)).
- **Pen and Pencil brushes.** The Pen lays tapered ink that thins with speed (and follows pen pressure). The Pencil draws graphite on paper grain and builds up as you go over it.
- **Fill as a layer effect.** Fade a layer's own pixels and keep its stroke, glow and shadow, so you can make outlined or glowing text. Photoshop files bring their layer effects with them.
- **Export as WebP**, lossy or lossless, with transparency.
- **16-bit Photoshop files** import at 16 bits, including ZIP-compressed channels. Layered PSD export uses less memory.
- **Curves** colors each channel, and **Reset all** resets every channel. A filter's panel has its own undo (Ctrl+Z).
- Up and Down arrows step every number field (Shift steps by ten), a crosshair while placing a light, and a lighter light theme.

<p align="center">
  <img src="docs/screenshots/fill-effect.jpg" alt="Outlined, glowing text over an aurora: a text layer with Fill at 0%, a stroke and an outer glow, with the Effects panel open on Fill" width="920">
</p>

<p align="center">
  <img src="docs/screenshots/mcp-settings.jpg" alt="A pen and pencil sketch drawn through MCP, with Settings › General showing Allow MCP control and Connect buttons for ChatGPT, Claude and Claude Code" width="920">
</p>

**0.7.6.4: an Ubuntu theme and a complete light theme.**
- View › Theme › Ubuntu: Ubuntu's grays, rounded menus with a gray highlight, and orange pill-shaped OK and Save buttons.
- The light theme now reaches the rulers, the Levels, Curves and Camera Raw graphs, and the checkerboard behind layer thumbnails.

**0.7.6: synced with macOS Compositor 1.7.6.**
- **Movie layers.** Import MOV and MP4 files, play them with sound, scrub them on the canvas, grab any frame as a still layer, and relink a moved movie. Projects link to the movie instead of copying it.
- **Softer brushes** at low hardness.
- **A compact GIF timeline** with a frame scrubber.
- **Solid toolbar pills** and clearer project tabs.

<p align="center">
  <img src="docs/screenshots/movie-layers.jpg" alt="A movie layer scrubbed to 3 seconds on the canvas, with the movie bar under it and MOV in the Layers panel" width="920">
</p>

## Features

- **Layers**: folders, 24 blend modes, clipping, layer and folder masks, layer styles (including Fill), live adjustment and filter layers, Align and Distribute.
- **Transforms**: non-destructive move, scale, rotate, flip and distort, with snapping, rulers, guides and on-canvas distances.
- **Shapes and text**: editable rectangles, ellipses and lines, and inline text with per-letter fonts and colors.
- **Selections**: marquee, lasso, magic wand, Color Range and content-aware fill.
- **Painting**: airbrush, pen and pencil brushes, eraser, healing, clone, smudge, blur, Liquify, gradients and pen pressure.
- **Adjustments and filters**: Levels, Curves, Hue/Saturation, a full Camera Raw filter, blurs, Sharpen, Reduce Noise, Lens Effects, **Rim Light**, **Volumetric Light** and more, most as adjustment layers. **Remove Background** and depth run on local AI models.
- **GIFs and movies**: animated GIF layers with a frame timeline, and GIF export that plays the file before it is saved. MOV/MP4 movie layers with playback and scrubbing.
- **Files**: `.comp` projects shared with the macOS app, PSD import (8- and 16-bit, with layer effects) and layered PSD export, SVG, PDF, Camera RAW, HEIC, WebP import and export, EXR, PNG, JPEG and TIFF. 16-bit, HDR and CMYK.
- **Fast**: a Vulkan renderer for the canvas and filters, with every CPU core as fallback ([GPU notes](docs/GPU_ROLLOUT.md)).
- **AI apps**: MCP control for ChatGPT's Codex, Claude and Claude Code ([docs](docs/mcp.md)), or agents and scripts writing `.comp` projects that update live on the canvas ([how](docs/writing-comp-files.md)).
- **Linux-native**: dark, light, Ubuntu or system theme, HiDPI, Wayland, custom shortcuts, Search Commands (Ctrl+F), and a daily update check you can turn off in Settings.

<p align="center">
  <img src="docs/screenshots/new-filters.jpg" alt="Before and after: Volumetric Light adds sunbeams and haze to a forest path; Rim Light catches the edges of a red maple leaf" width="920">
</p>

## Install

Download the [AppImage or Debian package](https://github.com/ClaudiuJitea/compositorLX/releases/latest). Both need glibc 2.43 or newer (Ubuntu 26.04).

```sh
# AppImage: everything bundled
chmod +x CompositorLX-0.9.3.1-x86_64.AppImage
./CompositorLX-0.9.3.1-x86_64.AppImage

# Debian / Ubuntu: use apt, which installs the libraries it needs (dpkg -i doesn't)
sudo apt install ./compositorlx_0.9.3.1_amd64.deb
```

A Vulkan driver is optional; without one the CPU renders everything. Verify downloads with `sha256sum --check SHA256SUMS`.

## Build from source

```sh
sudo apt install qt6-base-dev qt6-image-formats-plugins qt6-multimedia-dev libheif-dev libraw-dev zlib1g-dev \
    libopenexr-dev libimath-dev liblcms2-dev libjpeg-dev libtiff-dev liblensfun-dev liblensfun-data-v1 \
    libpoppler-qt6-dev libgif-dev libwebp-dev libvulkan-dev libavformat-dev libavcodec-dev libswscale-dev cmake ninja-build

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
./build/compositor-lx
```

The first configure downloads a checksum-pinned ONNX Runtime and the U²-Net model. `./packaging/build-packages.sh` builds the AppImage and `.deb`.

## Version history

- **0.9.3.1**: full parity audit. Animated GIF export preview, automatic update checks, points placed on the canvas, canvas sampling in every color picker, the floating Amount panel, MCP and panel fixes ([details](docs/UPSTREAM_SYNC_1.9.3.md)).
- **0.9.3**: macOS 1.9.3 sync. MCP control and Settings, Pen and Pencil, the Fill effect and PSD layer effects, WebP export, 16-bit PSD import ([details](docs/UPSTREAM_SYNC_1.9.3.md)).
- **0.7.6.4**: Ubuntu theme; the light theme reaches rulers, graphs and thumbnails.
- **0.7.6.3**: live distort, sharp distorted text, Type bar color swatch and Edit Text.
- **0.7.6.2**: smooth painting on large pictures, working tool shortcuts, a new eyedropper.
- **0.7.6.1**: UI polish: slim sliders, flat controls, smaller menus, dialogs sized to their titles.
- **0.7.6**: macOS 1.7.6 sync. Movie layers, softer brushes, compact GIF timeline ([details](docs/UPSTREAM_SYNC_1.7.6.md)).
- **0.7.0–0.7.2**: macOS 1.7.0 sync. Sharpen, Reduce Noise, Rim Light, Volumetric Light, editable shapes, Align and Distribute, PSD export ([details](docs/UPSTREAM_SYNC_1.7.0.md)).
- **0.5.x**: Lens Effects, GIF layers, PDF import, 16-bit and HDR, CMYK, the Vulkan renderer.
- **0.4.x and earlier**: themes and Wayland, per-letter text, Camera RAW, layer effects, PSD/SVG import.

All releases: [releases page](https://github.com/ClaudiuJitea/compositorLX/releases).

## License

MIT. CompositorLX is a Linux port of [Compositor](https://github.com/robbietilton/Compositor) by Wonder Assembly LLC, whose pixel kernels are in `vendor/compositor-rendering/`. PDF rendering uses Poppler (GPL-2.0-or-later), so binaries linked with it are distributed under GPL-2.0-or-later; giflib, FFmpeg, ONNX Runtime and U²-Net keep their own licenses (notices in `packaging/licenses/`).

Screenshots: *Bluebells Suspended In Time* and *Red Acer* by mendhak, and *Big Dipper* by mizuno-as, from the Ubuntu wallpapers ([CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/)). The edited versions and the movie made from *Red Acer* are shared under the same license. The editor renders them itself with `tools/ReadmeShots.cpp`.
