# Modern 3D Renderer Architecture (`CTR-NX-HD`)

This document describes the **Modern 3D** rendering pipeline implemented for Nintendo Switch (`deko3d`) on top of `ctr-native`.

---

## 1. High-Level Pipeline

In **Classic** and **Enhanced** modes, CTR emits PS1 `POLY_F3/FT3/G3/GT3` primitives into an Ordering Table (`OT`) and replays them through a 2D-projected PS1 rasterizer.

In **Modern 3D** mode, the Switch backend adds a true world-space 3D `deko3d` pass (`world3d_vsh.glsl` / `world3d_fsh.glsl`) with a `Z24S8` depth buffer while leaving 2D HUD, menus, minimap, and particles on the existing PS1 OT path:

```
MainFrame_RenderFrame
  ├── RenderBucket_ExecuteAllInstances()
  │     └── RenderBucket_DrawInstPrim_*()
  │           └── NxModern3D_SubmitInstanceTri()  ──► s_instVerts / s_objVerts
  ├── RenderAllTires()  (skipped if NxModern3D_HasKartObj() != 0)
  ├── RenderAllLevelGeometry()
  │     └── NxModern3D_QueueLevel()               ──► builds ViewProj UBO, caches level VBO
  └── DrawOTag()
        ├── OT[0x3ff..0x3fe] (skybox / backdrop)
        ├── NxModern3D_DrawLevel()                ──► draws level VBO + s_instVerts + s_objVerts
        └── OT[0x3fe..0x000] (HUD, minimap, particles, text)
```

### Frame-Order Synchronization
Notice that `RenderBucket_ExecuteAllInstances()` runs **before** `RenderAllLevelGeometry()` inside `MainFrame_RenderFrame.c`. Because of this:
- `NxModern3D_QueueLevel()` sets `s_modern3dInLevel = true` and `nxg.modern3dQueued = true`, **without** clearing `s_instVerts` / `s_objVerts`.
- `NxModern3D_DrawLevel()` draws the level VBO + `s_instVerts` + `s_objVerts`, and then clears `s_instVerts`, `s_objVerts`, and `s_emittedModelInsts` at the end of the draw.
- On non-level screens (Main Menu, character select, title screen), `NxModern3D_HasQueued()` is false at `DrawOTag()`, so `NxModern3D_EndNonLevelFrame()` resets `s_modern3dInLevel = false` and clears all instance buffers so menus always render cleanly through the PS1 path.

---

## 2. Vertex Format & Uniforms

Defined in `ctr-native/platform/switch/nx_renderer.inc` and consumed by `world3d_vsh.glsl` / `world3d_fsh.glsl`:

### `World3DVertex` (44 bytes)
| Field | Type | Purpose |
| :--- | :--- | :--- |
| `x, y, z` | `float[3]` | World-space position |
| `nx, ny, nz` | `float[3]` | World-space surface normal |
| `r, g, b, a` | `u8[4]` (`Unorm`) | Vertex color (PS1 `0..128` -> doubled in shader) |
| `u, v` | `float[2]` | PS1 VRAM UVs (`0..255`) or normalized `s_hdAtlas` UVs |
| `tpage, clut, flags, pad` | `u16[4]` (`Uscaled`) | `tpage`, `clut`, `flags` (`1`=textured, `4`=isKart, `8`=isWater), `pad` (`1`=HD atlas) |

### `World3DUbo`
| Uniform | Contents |
| :--- | :--- |
| `u_viewProj` | Column-major `mat4` built from `pb->matrix_CameraTranspose`, `pb->distanceToScreen_PREV`, and `aspect` (`16:9` or `4:3`) |
| `u_camPos` | `xyz` = `pb->pos`, `w` = elapsed seconds (`fmod(t, 1000)`) for water ripple animation |
| `u_sunDir` | `xyz` = sun direction `(0.45, 0.82, 0.35)`, `w` = fog start (`6000`) |
| `u_fogColor` | `rgb` = `level->clearColor`, `a` = fog end (`24000`) |

---

## 3. Level Geometry & Water Handling

`NxModern3D_BuildLevelCache(struct Level *level)` converts the active `mesh_info` (`QuadBlock` + `Vertex` arrays) once per level load:
- **BSP Leaf Filtering**: Only `QuadBlock`s referenced by renderable `BSP` leaf nodes (`BSP_NODE_FLAG_LEAF`, skipping invisible collision-only/kill-plane blocks) are cached.
- **Invisible Boundary Wall Culling**: Solid bright-red invisible boundary quads (`color_hi[0] >= 220 && color_hi[1] <= 15 && color_hi[2] <= 15` with no texture) are skipped.
- **Water Detection**: `flags |= 8` (`isWater`) is set strictly when `(qb->terrain_type == TERRAIN_WATER)`. In `world3d_fsh.glsl`, `isWater` perturbs the surface normal with dual scrolling procedural ripples and adds specular sun glints while preserving the classic PS1 water texture.

---

## 4. Instance Pass & `RenderBucket` Hooks

`NxModern3D_SubmitInstanceTri(const struct RenderBucketDrawContext *ctx, const struct TextureLayout *tex)` is hooked at the entry of:
- `RenderBucket_DrawInstPrim_NormalAtRange`
- `RenderBucket_DrawInstPrim_DepthFadeAtRange`
- `RenderBucket_DrawInstPrim_ClampDepthAtRange`
- `RenderBucket_DrawInstPrim_LitTextureAtRange`
- `RenderBucket_DrawInstPrim_GhostAtRange`

### Why `ctx->tempPacked[1..3]` Instead of `MFC2(0..5)`
On PS1 triangle strips (`RTPS`), `RenderBucket_Normal.c` only loads `V0` (`MFC2(0..1)`) on strip continuation vertices and shifts the GTE `SXY` FIFO, leaving `V1` and `V2` (`MFC2(2..5)`) stale. `RenderBucket_Normal.c` maintains the true 3-vertex sliding window in `ctx->tempPacked[1..3]` (aligned with `ctx->tempColor[1..3]`), which is what `NxModern3D_SubmitInstanceTri` reads.

### World-Space Transform
Instead of using `idpp->mvp` (which bakes in `pb->matrix_ViewProj` and `depthShift`), `NxModern3D_SubmitInstanceTri` transforms `mv[i]` directly into world space:
1. Unshift `<< 2` (`* 0.25f`).
2. Multiply by `ctx->mh->scale / 4096.f` and `ctx->inst->scale / 4096.f` (with `0.55f` scale on `turbo` / `fire` / `exhaust` PS1 cones).
3. Transform by `ctx->inst->matrix`.

### Crease-Aware Smooth Normals
For PS1-geometry instances (`s_instVerts`), `NxModern3D_RefineInstances()` welds shared vertex positions on a `2`-unit spatial hash grid and accumulates area-weighted normals, applying the smooth normal when `dot(faceN, smoothN) > 0.55f` so curved surfaces shade smoothly while sharp edges (crates, fins) remain crisp.

---

## 5. Shader Details (`world3d_fsh.glsl`)

- **Sharp-Bilinear PSX Sampling (`sampleSharpPSX`)**: Snaps UVs toward texel centers inside `4×` upscaled PS1 VRAM pages (`4bpp`, `8bpp`, `16bpp` CLUT lookup) to eliminate blocky nearest-neighbor stair-stepping without blurring pixel art.
- **HD Atlas Sampling**: When `v_meta.w > 0.5`, samples `s_hdAtlas` (`2048×2048` `RGBA8`).
- **Lighting**: Hemisphere ambient (`hemi`), wrapped diffuse (`wrapDiff`), Blinn-Phong specular (`shininess = 48.0`, `spec = 0.42` for `isKart`), and Fresnel rim lighting (`0.34` for `isKart`). Static world-space ground micro-noise is disabled on `isKart` so noise never swims across moving characters or karts.

