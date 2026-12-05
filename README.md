# BaiserPortableRenderer

A GPU renderer for PSP static recompilations built on
[psprecomp](https://github.com/vVKamiVv/psprecomp). It draws what the PSP's graphics chip
(the GE) was asked to draw, on Vulkan, Direct3D 12 or Metal, at any resolution.

**Status:** skeleton. The backend fills psprecomp's interface but draws nothing yet; its `init`
fails, so a host keeps psprecomp's software backend.

## How it fits

psprecomp walks a game's display lists, tracks the GE's state, transforms and clips the
geometry, and hands each assembled primitive to a *backend* (`psprecomp/render.h`):

| Part | Lives in |
|---|---|
| Display-list interpreter, vertex decoding, lighting, clipping | psprecomp (`src/hle/ge.c`) |
| Software rasterizer: the reference | psprecomp (`src/render.c`) |
| GPU backend | this repository |

A host selects the backend by name (`"baiser"`). Every GPU frame can be checked against the
software rasterizer on the same display list: a frame that differs means a bug in one of them.

## Planned

1. Presenter: an SDL3 window showing the software rasterizer's frames, scaled.
2. GPU drawing at native resolution through SDL3's GPU API: GE texture functions, blending,
   alpha test, fog, dithering, depth, culling, CLUT textures, a texture cache, VRAM
   framebuffers as render targets. Checked against the software rasterizer frame by frame.
3. Beyond the PSP: higher internal resolution, anti-aliasing, anisotropic filtering, full
   colour output, PPSSPP-format texture packs.
4. Smooth frame rates: in-between frames from interpolated camera and object matrices, for
   games whose logic runs at 30 or 60 fps.
5. The rest of the GE, for games that use it: stencil (the framebuffer alpha), colour test,
   logic ops, write masks, skinning, morphing, patches, block transfers, mip levels and
   texture projection. Each is added to psprecomp's software rasterizer first (its
   `docs/RENDERER.md`, "Not yet built"), then here.

## Building

```
git clone --recursive https://github.com/vVKamiVv/BaiserPortableRenderer.git
cmake -S BaiserPortableRenderer -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

psprecomp comes in as a submodule (`external/psprecomp`); only its headers are used. To build
against another psprecomp checkout, set `BPR_PSPRECOMP_DIR`.

## Licence

MIT. See [LICENSE](LICENSE). psprecomp is MIT as well (copyright sp00nznet).
