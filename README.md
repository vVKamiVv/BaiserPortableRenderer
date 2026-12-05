# BaiserPortableRenderer

A GPU renderer for PSP static recompilations built on
[psprecomp](https://github.com/vVKamiVv/psprecomp). It draws what the PSP's graphics chip
(the GE) was asked to draw, on Vulkan, Direct3D 12 or Metal, at any resolution.

**Status:** the SDL3 platform layer (window, input, audio and presenter) is in place. The GPU
backend is a skeleton: it fills psprecomp's interface but draws nothing yet; its `init` fails, so
a host keeps psprecomp's software backend.

## How it fits

psprecomp walks a game's display lists, tracks the GE's state, transforms and clips the
geometry, and hands each assembled primitive to a *backend* (`psprecomp/render.h`):

| Part | Lives in |
|---|---|
| Display-list interpreter, vertex decoding, lighting, clipping | psprecomp (`src/hle/ge.c`) |
| Software rasterizer: the reference | psprecomp (`src/render.c`) |
| GPU backend | this repository |
| Window, input, audio, presenter (SDL3) | this repository (`baiser_platform`) |

A host selects the backend by name (`"baiser"`). Every GPU frame can be checked against the
software rasterizer on the same display list: a frame that differs means a bug in one of them.

The platform layer (`include/bpr/platform.h`, `src/platform.c`) replaces psprecomp's Win32
window. The window lives on the process's main thread, as macOS requires, so the host runs the
game on a thread of its own: `bpr_window_open` opens the window on the main thread, the host
starts the game's thread, then `bpr_window_run(quit)` runs the window there until it is closed or
`quit` returns nonzero. `bpr_window_closed` can be asked from any thread.

The window reads the game's front buffer (`psp_display_read`) and draws it through SDL's GPU API
(Direct3D 12, Vulkan or Metal), scaled with the PSP's aspect. It presents a picture only when the
game shows a new one (`psp_display_vblanks` changed), with vsync, so a variable-refresh display
follows the game's frame rate; window changes and a stalled game still redraw every 100 ms. The
same thread turns the keyboard and a gamepad into sceCtrl input (`psp_ctrl_set`); gamepads are
mapped by position (south = Cross), and the full table is in `platform.h`. F11 turns borderless
fullscreen on and off, Alt+Enter exclusive fullscreen (at the desktop's mode). F2 cycles three
filters: sharp bilinear (the default: a nearest copy at the largest whole multiple that fits,
then linear to the window), nearest and linear. `bpr_audio_start` plays 16-bit stereo through SDL3, pulling samples from a host
callback.

## Planned

1. Presenter (done): an SDL3 window showing the software rasterizer's frames, scaled. See
   the platform layer above.
2. GPU drawing at native resolution through SDL3's GPU API: GE texture functions, blending,
   alpha test, fog, dithering, depth, culling, CLUT textures, a texture cache, VRAM
   framebuffers as render targets. Checked against the software rasterizer frame by frame.
3. Beyond the PSP: higher internal resolution, anti-aliasing, anisotropic filtering, full
   colour output, PPSSPP-format texture packs.
4. Smooth frame rates: in-between frames from interpolated camera and object matrices, for
   games whose logic runs at 30 or 60 fps.
5. The rest of the GE, for games that use it: stencil (the framebuffer alpha), colour test,
   logic ops, write masks, skinning, patches, block transfers, mip levels and
   texture projection. Each is added to psprecomp's software rasterizer first (its
   `docs/RENDERER.md`, "Not yet built"), then here.

## Building

```
git clone --recursive https://github.com/vVKamiVv/BaiserPortableRenderer.git
cmake -S BaiserPortableRenderer -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

psprecomp comes in as a submodule (`external/psprecomp`). The backend uses only its headers;
`baiser_platform` calls psprecomp's `psp_display_read` and `psp_ctrl_set`, so a host links
psprecomp as well. To build against another psprecomp checkout, set `BPR_PSPRECOMP_DIR`.

The option `BPR_SDL3` (on by default) builds `baiser_platform`. The first configure fetches
SDL3 (release-3.4.22) from [libsdl-org/SDL](https://github.com/libsdl-org/SDL) and links it
statically, so it needs internet. `-DBPR_SDL3=OFF` builds the backend alone. The tests are
`test_backend` and, with SDL3, `test_platform` (letterbox maths and stick mapping; it opens no
window).

CI (`.github/workflows/ci.yml`) builds and runs the tests on Windows and Ubuntu runners. A macOS
runner passed once (commit dd253e0) and is left out for now.
On Linux, SDL3 needs the X11, Wayland and audio dev packages listed there.

## Licence

MIT. See [LICENSE](LICENSE). psprecomp is MIT as well (copyright sp00nznet).
