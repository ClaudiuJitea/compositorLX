<p align="center">
  <img src="packaging/icons/compositor-lx-256.png" width="112" alt="CompositorLX icon">
</p>

<h1 align="center">CompositorLX</h1>

<p align="center">
  <b>A native Linux image compositor</b> with layers, masks, movies and Photoshop-style tools.<br>
  The Linux port of <a href="https://github.com/robbietilton/Compositor">Compositor</a> for macOS, in C++ and Qt 6. Free, open source, and everything runs on your own computer.
</p>

<p align="center">
  <a href="https://github.com/ClaudiuJitea/compositorLX/releases"><img alt="Version" src="https://img.shields.io/badge/version-1.2.1-blue"></a>
  <img alt="License" src="https://img.shields.io/badge/license-MIT-5b8def">
  <img alt="Qt" src="https://img.shields.io/badge/Qt-6.5+-41CD52">
  <img alt="Platform" src="https://img.shields.io/badge/platform-Linux%20x86__64-orange">
</p>

<p align="center">
  <a href="#install">Install</a> ·
  <a href="#features">Features</a> ·
  <a href="#compatibility-with-the-mac-app">Mac compatibility</a> ·
  <a href="#documentation">Documentation</a> ·
  <a href="#build-from-source">Build</a> ·
  <a href="https://github.com/ClaudiuJitea/compositorLX/releases">Releases</a>
</p>

<p align="center">
  <img src="docs/screenshots/volumetric-light.jpg" alt="CompositorLX with the Volumetric Light panel casting sunbeams through a bluebell forest" width="920">
</p>

## Install

Download the AppImage or the Debian package from the [latest release](https://github.com/ClaudiuJitea/compositorLX/releases/latest).

```sh
# AppImage: everything bundled
chmod +x CompositorLX-1.2.1-x86_64.AppImage
./CompositorLX-1.2.1-x86_64.AppImage

# Debian / Ubuntu: use apt, which installs the libraries it needs (dpkg -i doesn't)
sudo apt install ./compositorlx_1.2.1_amd64.deb
```

| Requirement | |
| --- | --- |
| System | 64-bit x86 Linux with glibc 2.43 or newer (Ubuntu 26.04). Older systems can [build from source](#build-from-source). |
| Graphics | A Vulkan driver is optional. Without one, the CPU renders everything. |

Check a download with `sha256sum --check SHA256SUMS --ignore-missing`.

## What's new in 1.2.1

Synced with macOS Compositor 2.2.1.

- **Warp** bends a layer with a mesh of points, curve handles and pins.
- **Perspective Crop** straightens something photographed at an angle from its four corners.
- **Pixelate** and **Retro Print** filters, and a brightness Threshold for Bloom / Glow.
- **Content-Aware Fill** continues textures past the picture's edge and can leave areas out.
- **Camera RAW** files become 16-bit layers. White balance, exposure and tone are rewritten, and the sliders respond at once.
- **Camera Raw presets** save a look and apply it to other pictures.
- **MOV export** for documents with a movie layer, with its sound.
- **Filter previews** stay quick on large pictures, and Settings chooses which filters the menus list.

<p align="center">
  <img src="docs/screenshots/warp.jpg" alt="A photo of a red maple leaf bent with the Move tool's Warp, its mesh of points and curve handles over the canvas" width="920">
</p>

[Everything that changed, and the fixes](docs/UPSTREAM_SYNC_2.2.1.md) · [Earlier releases](https://github.com/ClaudiuJitea/compositorLX/releases)

## Features

| | |
| --- | --- |
| **Layers** | Folders, 24 blend modes, clipping, layer and folder masks, layer styles, live adjustment and filter layers, Align and Distribute |
| **Transforms** | Non-destructive move, scale, rotate, flip and distort, mesh Warp, Perspective Crop, snapping, rulers and guides |
| **Selections** | Marquee, lasso, magic wand, Color Range, Select Subject, Content-Aware Fill |
| **Painting** | Airbrush, pen and pencil brushes with pen pressure, eraser, healing, clone, smudge, blur, Liquify, gradients |
| **Shapes and text** | Editable rectangles, ellipses and lines. Text edited on the canvas, with fonts and colors per letter |
| **Color** | Levels, Curves, Hue/Saturation, Color Balance, Gradient Map, and a Camera Raw filter with presets |
| **Filters** | Blurs, Sharpen, Reduce Noise, Lens Effects, Rim Light, Volumetric Light, Dither, Pixelate, Retro Print and more, most also as adjustment layers |
| **Motion** | Animated GIF layers with a timeline. MOV and MP4 movie layers with sound. GIF and MOV export |
| **Depth and color space** | 8-bit, 16-bit and HDR documents, ICC profiles, CMYK |
| **Performance** | Vulkan rendering for the canvas and many filters, with a multi-core CPU fallback |
| **Desktop** | Dark, light, Ubuntu and system themes, HiDPI, Wayland, custom shortcuts, Search Commands (Ctrl+F) |

<p align="center">
  <img src="docs/screenshots/retro-print.jpg" alt="A maple leaf as halftone dots, with the Retro Print panel's Dot Size, Ink, Grain, Color Separation, Distress and Glow sliders" width="920">
</p>

<p align="center">
  <img src="docs/screenshots/new-filters.jpg" alt="Before and after: Volumetric Light adds sunbeams and haze to a forest path; Rim Light catches the edges of a red maple leaf" width="920">
</p>

<p align="center">
  <img src="docs/screenshots/fill-effect.jpg" alt="Outlined, glowing text over an aurora: a text layer with Fill at 0%, a stroke and an outer glow, with the Effects panel open on Fill" width="920">
</p>

### File formats

| | Open | Save |
| --- | :---: | :---: |
| Compositor project (`.comp`) | ✓ | ✓ |
| Photoshop (`.psd`), 8- and 16-bit, layered | ✓ | ✓ |
| PNG, JPEG, TIFF, WebP | ✓ | ✓ |
| OpenEXR | ✓ | HDR documents |
| PDF | ✓ | ✓ |
| GIF, animated | ✓ | ✓ |
| Movies: MOV | ✓ | ✓ |
| Movies: MP4 | ✓ | |
| Camera RAW, HEIC, SVG | ✓ | |

### Works with AI apps

ChatGPT's Codex, Claude and Claude Code can work in the editor you see, through MCP: add layers, text and shapes, paint, adjust, mask, preview and export, all in the normal undo history. It is off until you turn it on in **Edit › Settings**, which connects each app with one click. [How it works](docs/mcp.md)

<p align="center">
  <img src="docs/screenshots/mcp-settings.jpg" alt="A pen and pencil sketch drawn through MCP, with Settings › General showing Allow MCP control and Connect buttons for ChatGPT, Claude and Claude Code" width="920">
</p>

### Private by design

CompositorLX doesn't upload your pictures. Remove Background and depth run on bundled local models. The only connection it makes by itself is a daily update check, which sends nothing but the app's version and can be turned off in Settings. If you connect an AI app, that app can see what it previews or exports from the editor, and its own privacy terms apply.

## Compatibility with the Mac app

CompositorLX follows the Mac app release by release, one major version behind: LX 1.2.1 matches Compositor 2.2.1. Both use the same `.comp` format, and the painting, healing and mesh kernels are the Mac's own C code.

Some parts of macOS don't exist on Linux, so these results are close rather than identical:

| | macOS | Linux |
| --- | --- | --- |
| Camera RAW | Apple's RAW engine | LibRaw, with a tone curve measured from cameras' own pictures |
| Remove Background | Apple Vision | U²-Net |
| Text | Core Text | Qt with HarfBuzz and FreeType. The same fonts must be installed |
| Filters | Core Image and Metal | The same formulas on Vulkan and the CPU |

The port is checked against the Mac app's source code and tests. It has not been compared side by side on a Mac, and it has been run on Intel graphics and software Vulkan, but not yet on AMD or NVIDIA. [The full list of differences](docs/UPSTREAM_SYNC_2.2.1.md#linux-differences)

## Documentation

| | |
| --- | --- |
| [MCP control](docs/mcp.md) | Connecting AI apps, and the tools they get |
| [Writing `.comp` files](docs/writing-comp-files.md) | Building projects from scripts, updated live on the canvas |
| [Project format](docs/project-format.md) | What is inside a `.comp` project |
| [GPU rendering](docs/GPU_ROLLOUT.md) | What runs on Vulkan, settings and fallbacks |
| [Sync with 2.2.1](docs/UPSTREAM_SYNC_2.2.1.md) · [1.9.3](docs/UPSTREAM_SYNC_1.9.3.md) | What was ported, what differs, how it was checked |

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

The first configure needs a network connection: it downloads a checksum-pinned ONNX Runtime and the U²-Net model. `./packaging/build-packages.sh` builds the AppImage and `.deb`, and runs the test suites on the way.

## Contributing

Bug reports and pull requests are welcome in [Issues](https://github.com/ClaudiuJitea/compositorLX/issues). For a bug, include your distribution, desktop, graphics card and driver, and the steps that lead to it. Reports from AMD and NVIDIA graphics are especially useful. Run `ctest --test-dir build` before opening a pull request.

## License

MIT. CompositorLX is a Linux port of [Compositor](https://github.com/robbietilton/Compositor) by Wonder Assembly LLC, whose pixel kernels are in `vendor/compositor-rendering/`. PDF rendering uses Poppler (GPL-2.0-or-later), so binaries linked with it are distributed under GPL-2.0-or-later; giflib, FFmpeg, ONNX Runtime and U²-Net keep their own licenses (notices in `packaging/licenses/`).

Screenshots: *Bluebells Suspended In Time* and *Red Acer* by mendhak, and *Big Dipper* by mizuno-as, from the Ubuntu wallpapers ([CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/)). The edited versions and the movie made from *Red Acer* are shared under the same license. The editor renders them itself with `tools/ReadmeShots.cpp`.
