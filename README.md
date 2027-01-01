# CTR-NX-HD

**CTR-NX-HD** is an enhanced Nintendo Switch (`deko3d`) port of **Crash Team Racing** (PS1, NTSC-U, `SCUS-94426`), forked from [CTR-NX](https://gitlab.com/alexyt2021es/CTR-NX) and based on [ctr-native](https://github.com/CTR-tools/ctr-native) (CTR-ModSDK).

> **This project is FREE and open source under GPL-3.0.**
> **No copyrighted game data, ROMs, textures, or 3D models are included in this repository.** You must supply your own legally obtained NTSC-U disc image (`SCUS-94426`) and any optional custom asset packs.

---

## Features

- **Live Graphics Mode Toggle** (`-` + `+` menu):
  - **Modern 3D** *(default)*: True floating-point 3D world-space `deko3d` track and instance renderer with a `Z24S8` hardware depth buffer, hemisphere ambient + directional sun + Blinn-Phong specular + rim lighting, smooth crease-aware normals, sharp-bilinear PS1 texture upscaling, true 16:9 widescreen projection, and subtle animated water ripples.
  - **Enhanced**: High-resolution internal framebuffer (`768×432` / `1024×576`) with bilinear filtering and widescreen.
  - **Classic**: Authentic PS1-style rendering.
- **External HD Asset Replacement (`sdmc:/switch/ctr-nx/modern/`)**:
  - Drop custom Wavefront `.obj` + `.png` models into `modern/models/<name>.obj` to replace drivers, karts, crates, Wumpa fruit, and masks.
  - Automatic shared `kart.obj` attachment for driver models, gating off 2D PS1 `RenderAllTires` when `kart.obj` supplies 3D wheels.
  - `2048×2048` `RGBA8` external HD texture atlas (`modern/textures/`) + built-in **Dump track textures** tool in the `-` + `+` menu.
- **Quality-of-Life**:
  - **`-` + `B` Intro Skip**: Skip the opening logos/cutscene straight to the Main Menu.
  - Track-load stability fixes (`driverModelExtras[0..2].model = NULL`).

---

## Quick Start (Nintendo Switch / Ryujinx)

1. Copy the compiled `ctr-nx.nro` to `sdmc:/switch/ctr-nx/ctr-nx.nro`.
2. Place your legally owned PS1 NTSC-U disc files in `sdmc:/switch/ctr-nx/` according to the upstream `CTR-NX` layout (`ctr-u.bin` / extracted `assets/`).
3. *(Optional)* Place custom `.obj` + `.png` models in `sdmc:/switch/ctr-nx/modern/models/` and HD PNG textures in `sdmc:/switch/ctr-nx/modern/textures/`.
4. Launch **CTR-NX-HD** from the Homebrew Menu (or Ryujinx).

### Shortcuts
- **`-` + `+`**: Open the in-game **CTR-NX** settings overlay (switch between **Modern 3D**, **Enhanced**, and **Classic**, change internal resolution, or dump track textures).
- **`-` + `B`**: Skip intro logos to the Main Menu.

---

## Building from Source

Building requires Docker with `devkitpro/devkita64` (includes `devkitA64`, `libnx`, `deko3d`, `uam`, `libpng16`, and `zlib`):

```bash
docker run --rm -v "$(pwd)":/work -w /work devkitpro/devkita64 bash /work/nx-build.sh
```

Output artifacts are written to `build-nx/ctr-nx.nro` and `build-nx/ctr-nx.sym`.

---

## Documentation

- [Modern 3D Renderer Architecture](docs/MODERN_3D_ARCHITECTURE.md) — `deko3d` pipeline, shaders, frame-order synchronization, `RenderBucket` hooks, and `Z24S8` depth setup.
- [Custom Assets Guide](docs/CUSTOM_ASSETS_GUIDE.md) — Creating and installing `.obj` + `.png` 3D models, shared `kart.obj` alignment, texture dumping, and CTR model name reference.

---

## License & Credits

- Licensed under **GPL-3.0** (see [LICENSE](LICENSE)).
- Upstream Switch port: [CTR-NX](https://gitlab.com/alexyt2021es/CTR-NX).
- Decompilation / native base: [ctr-native](https://github.com/CTR-tools/ctr-native).
- *Crash Team Racing* and all related characters/assets are trademarks of their respective owners. This project is not affiliated with or endorsed by them.
