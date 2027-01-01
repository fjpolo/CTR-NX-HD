# Custom Assets Guide (`CTR-NX-HD`)

`CTR-NX-HD` supports external **3D `.obj` model replacement** and **HD `.png` texture packs** loaded from the Switch SD card (or Ryujinx virtual SD card) at runtime.

> All custom assets live under `sdmc:/switch/ctr-nx/modern/` and are loaded on demand. None are bundled with the repository.

---

## Directory Layout

```
sdmc:/switch/ctr-nx/
├── ctr-nx.nro
├── ctr-u.bin                  (or extracted assets/)
└── modern/
    ├── dump/                  (output from "Dump track textures")
    ├── textures/              (HD track/instance texture overrides)
    └── models/                (external 3D .obj + .png models)
```

---

## 1. Custom 3D Models (`modern/models/`)

Any CTR `Instance` model can be replaced by placing `<name>.obj` (and an optional `<name>.png` diffuse texture) inside `sdmc:/switch/ctr-nx/modern/models/`.

### Format Requirements
- **Geometry**: Wavefront **`.obj`** with triangulated faces (`f v/vt/vn v/vt/vn v/vt/vn`).
- **Texture**: **`.png`** (`RGBA` or `RGB`), **maximum `512×512`** per texture (packed into the `2048×2048` `s_hdAtlas` on load).
- **UVs**: Wrapped automatically (`u - floor(u)`, `v - floor(v)`) so UDIM or tiled UVs stay inside the atlas tile.
- **Coordinate System**: Y-up, `+Z` forward, scaled to CTR world units (e.g., `~68` units tall for drivers, `~105` units long for karts, `~105` units wide for crates with `+70` Y offset so the base sits on the track).

### Shared Kart Attachment (`kart.obj` + `kart.png`)
In the original PS1 game, driver models (`crash`, `coco`, `cortex`, etc.) include both the seated character and the kart chassis in a single mesh, while the 4 tires are drawn separately by `RenderAllTires()`.

When `kart.obj` is present in `modern/models/`:
- Any replaced driver model matching `crash*`, `coco*`, `cortex*`, `tiny*`, `dingo*`, `polar*`, `pura*`, or `ngin*` automatically renders `kart.obj` alongside the driver at the same `inst->matrix` and `inst->scale`.
- `RenderAllTires()` is automatically skipped when `kart.obj` is active so that `kart.obj`'s own 3D wheels render with `Z24S8` depth testing instead of 2D PS1 tire overlays.

### Common CTR Model Names
The renderer logs every unseen model name once to `runtime.log` (`Modern 3D model seen: <name> (mh=<lod_name>)`). Common names:

| CTR Model Name | Description | Notes |
| :--- | :--- | :--- |
| `crash` | Crash Bandicoot | Driver (attaches `kart.obj` if present) |
| `coco` | Coco Bandicoot | Driver (attaches `kart.obj` if present) |
| `cortex`, `tiny`, `dingo`, `polar`, `pura`, `ngin` | Other racers | Drivers (attach `kart.obj` if present) |
| `akubig` | Aku Aku (hub/hint mask) | Standalone mask |
| `crate_question` | `?` Weapon Crate | Offset `+70` Y recommended |
| `tnt` / `crate_tnt` | TNT Crate | Offset `+70` Y recommended |
| `nitro` | Nitro Crate | Offset `+70` Y recommended |
| `fruit` / `wumpa` | Wumpa Fruit | Track pickup |

> **Important**: Do **not** replace `crate_explosion` with a Nitro or `?` crate—`crate_explosion` is CTR's crate-shattering debris animation (`STATIC_CRATE_EXPLOSION`).

---

## 2. HD Track & Prop Textures (`modern/textures/`)

1. Launch **CTR-NX-HD** and enter a track or hub.
2. Press **`-` + `+`** to open the settings overlay and select **Dump track textures**.
3. Unique PS1 textures from the current level are written as PNGs into `sdmc:/switch/ctr-nx/modern/dump/` with exact hash filenames (`tex_<tpage>_<clut>_<umin>_<vmin>_<umax>_<vmax>.png`).
4. Upscale any dumped PNGs (up to `512×512`) and place them with the **exact same filename** in `sdmc:/switch/ctr-nx/modern/textures/`.
5. Re-enter the track—the `2048×2048` `s_hdAtlas` will automatically load and bind them.

