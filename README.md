# BaiserPortableRenderer

A GPU renderer for PSP static recompilations built on
[psprecomp](https://github.com/vVKamiVv/psprecomp). It draws what the PSP's graphics chip
(the GE) was asked to draw, on Vulkan, Direct3D 12 or Metal, at any resolution.

**Status:** the SDL3 platform layer (window, input, audio and presenter) and the GPU backend at
the PSP's own resolution are in place. It is built and tested with
[Persona's recomp](https://github.com/vVKamiVv/persona-psp-recomp). In Persona's 3D scenes on Direct3D 12 the GPU's frames
differ from the software rasterizer's by a mean of about 0.01 per channel (0 to 255); its title
screen on Vulkan by 0.001. It can also draw at up to 8 times that resolution, with MSAA and
without the PSP's dithering (`bpr_backend_options`), and draw frames in between the game's
(`bpr_backend_smooth`): in Persona's dungeon a frame drawn again matches the game's exactly, and
one moved on by the camera hook differs from the game's next by a mean of 0.1 to 0.8.

## Tested with other games

The aim is a renderer any PSP recomp can use, with the GE covered rather than any one game's
needs. Beyond Persona, it has been run in other games' recomps, each through a small adapter
kept outside this repository, with `BPR_CHECK` comparing every frame with the software
rasterizer's:

| Game | Recomp | Checked |
|---|---|---|
| Kingdom Hearts Birth by Sleep | [kh-bbs-recomp](https://github.com/dguillot-gh/kh-bbs-recomp) | 3D scenes: every frame matched |
| Monster Hunter Freedom Unite | [FreedomUniteRecomp](https://github.com/PateeerQ/FreedomUniteRecomp) | 3D scenes: every frame matched |
| Valkyria Chronicles II | [gallian-chronicles](https://github.com/amritadyne/gallian-chronicles) | into a battle: every frame matched |
| Valkyria Chronicles 3 | [gallian-chronicles](https://github.com/amritadyne/gallian-chronicles) | 3D scenes: every frame matched |

Runs went from about 5,000 to 22,000 frames each. What they found was fixed in the renderer, for
every game: the Vulkan fallback when a Direct3D 12 device can't be made, pictures and depth over
the same bytes copied back in draw order, a target's new layout handled on the GPU when its old
one ran past VRAM's end, and depth under a texture packed on the GPU. In Valkyria Chronicles II's
battles the GPU path now waits on no read-backs (the worst frame took 12 ms).

**Next:** [Phantasy Star Portable 2 Infinity's recomp](https://github.com/zmbkilla/PSP2I_Recomp),
built on psprecomp with Direct3D 11 and OpenGL renderers of its own, is the next game to be tested.

## How it fits

psprecomp walks a game's display lists, tracks the GE's state, transforms and clips the
geometry, and hands each assembled primitive to a *backend* (`psprecomp/render.h`):

| Part | Lives in |
|---|---|
| Display-list interpreter, vertex decoding, lighting, clipping | psprecomp (`src/hle/ge.c`) |
| Software rasterizer: the reference | psprecomp (`src/render.c`) |
| GE primitives to GPU triangles (no GPU code, unit-tested) | this repository (`baiser_prims`) |
| GPU backend, window, input, audio, presenter (SDL3) | this repository (`baiser`) |

A host calls `bpr_backend.init(480, 272)` and, if it succeeds, `psp_render_use(&bpr_backend)`.
Where a Direct3D 12 device can't be made (as beside a host's own Vulkan device on the same GPU),
`init` takes Vulkan.
The backend draws every primitive on the GPU into a render target per VRAM framebuffer, up to
512 x 1024 pixels as the software draws: the GE draws wherever its scissor reaches, not only the
480 x 272 a screen shows (a 512-wide target, a 512 x 512 texture drawn into). A target covers the
VRAM rows it has been drawn down to (272 at first), so its picture, copy-backs and the CPU writes it
watches stay within them, and the rows a primitive first reaches get VRAM's picture before the GPU
draws there, depth included. Its textures are as tall as that needs (272, 512 or 1024 rows): grown,
a target takes its picture back from VRAM, which gets the GPU's first (drawn larger, it loses its
detail that once). Guest
VRAM gets the GPU's picture, reduced to 1x, only when something reads a framebuffer: the game's
CPU, a block transfer, a texture, a palette (CLUT) load, or a host screenshot (a host reports its own reads and writes
with `psp_render_vram_access`, before they happen). Only the box the GPU drew into since is
written, so VRAM elsewhere keeps what the CPU put there. What the CPU writes goes back to the GPU,
one box at a time; a write that covers part of a pixel, or rows begun or ended part way, first
gets the GPU's picture into VRAM, and so does a change of a framebuffer's stride or format. Depth
goes back the same way: a read of a depth buffer (the CPU, a block transfer, a texture decoded on
the CPU, as a game reads its depth through VRAM's mirror at 0x04600000) first gets the GPU's depth into VRAM, in the
box the GPU wrote since, and so does a CPU write there before VRAM's depth replaces the GPU's
(compared under `BPR_CHECK`, as pictures are). A host whose CPU writes VRAM untrapped can find
them by comparing VRAM with a copy, put the old bytes back, report the write, then apply the
changed bytes, so the GPU's pictures there still go first.
A multisampled depth buffer can't be read back, so with MSAA every pass also writes the depth as
the software's at each pixel's centre into a colour target beside the picture, and that is
resolved and read instead (at an edge, its samples' mean). `BPR_LOW_POWER=1` takes the
low-power GPU where there are two (headless and in the window), to test on another vendor's. `BPR_SOFTWARE=1` has psprecomp's software rasterizer draw every primitive into VRAM as
well, so VRAM stays exact, at the cost of drawing everything twice; `BPR_CHECK=1` does that (0 or empty
leaves it off) and checks every GPU frame against the software one over all the target covers (its stride by
the rows drawn), logging the difference, and compares each picture and depth buffer copied back
with VRAM, the software's, instead of writing it, as well as each picture taken into the GPU's copy
of VRAM (counted in `bpr_backend_report`, with the pictures, new layouts and depth buffers taken
on the GPU instead and the time spent waiting on read-backs: depth's share and the worst frame's,
the check's own included); `BPR_CHECK_DIR`
saves frames that differ (`bpr/bpr.h`).

The GPU side follows the software rasterizer's rules rather than the GPU's own: the GE's 7/16
sample point, its sprite and line coverage, culling on 12.4 positions, flat shading from the last
vertex, near-plane cutting, and pieces for a primitive too long for one batch (`src/prims.c`), and per-pixel integer maths for the texture function,
1/16 bilinear weights, alpha test, fog, dither and 16-bit framebuffer formats
(`shaders/ge.hlsl`), as well as the colour test. At the PSP's size without MSAA a pixel is the
software's to the bit: each triangle's vertices carry the triangle as the software takes it, and
the shader computes its barycentrics the same way (integer edge functions at the sample point, times
1 / area in float; in 64 bits, made of two 32-bit words, for a triangle large enough to need them, as
a quad reaching far past the screen does) and colour, depth, fog, u, v and w from them in the software's order; a sprite's u
and v are its sums from the corner, and a division (perspective, texture projection) is rounded to
nearest as the CPU's, where the GPU's is only within 2.5 ulp. Which pixels a triangle covers is the
GPU's top-left rule, the same as the software's except in a sliver: the software decides an edge is
a right side with a truncated division, so a sample on an edge whose opposite vertex lies within a
subpixel of it can go the other way. Such a triangle is drawn as its pixel box, and the shader keeps
the pixels the software's edge tests pass. Drawn larger, the GPU interpolates.
Textures are decoded on the CPU by psprecomp and
cached by address, format and CLUT contents, their bytes hashed at a frame's first use and again
after VRAM under them changes (a picture copied back, a reported write), as when a game draws into
a buffer and textures from it twice in a frame. What reads a picture the GPU drew without the CPU
looking takes it from a copy of VRAM on the GPU instead of waiting on a copy-back
(`shaders/texels.hlsl`): a texture in one of the four direct formats over such a picture, and a
target given a new format or stride, as games reuse one buffer for passes in different formats.
The picture is packed into the copy as a copy-back writes it, the texture's texels (in its own
format, which may differ from the picture's: Kingdom Hearts Birth by Sleep reads its 16-bit
pictures as 32-bit texels) or the target's new layout are decoded from there, and the copy's pages
it went into go to guest VRAM only before something on the CPU side reads or writes there (a
reported access, a snapshot, a texture decoded on the CPU, the software drawing), so what lands in
VRAM is in the copy-backs' order. Swizzled, indexed and mip-mapped textures over such pictures are
still read back. Depth the GPU drew under such a texture is packed into the copy as well, before
the pictures drawn after it, where the GPU can sample its depth buffers (elsewhere it is read
back). Where a picture and a depth buffer share bytes, the one drawn last ends on top.
When the cache is half full, the textures not drawn
in the last 60 frames are let go (all of them, if that frees too little). The game's mip levels are drawn on the GPU, each at its own size
and a CLUT4 texture's levels with a palette each; the level, and the 1/16 step toward the next,
is chosen per primitive as the software chooses it, and in slope mode per pixel from the pixel's
w, as the software takes it on a triangle whose w varies. A projected texture (texture projection) is
drawn on the GPU as well, its u and v divided by q at each vertex. Depth test and blending are fixed function; a source factor that needs no
destination is applied in the shader with the software's rounding, and a dithered source term
below 0 gets a second pass, since a colour target can't hold a negative value. A doubled source
alpha (2 * As, 1 - 2 * As, either side) goes out as the shader's alpha, which the target never
keeps (its alpha byte is the stencil's), so the GPU's source-alpha factor reads it exactly. On a
565 framebuffer, which keeps no alpha, the destination's alpha is 0, as the software reads it.

What the fixed function can't draw as the software does reads the target in the shader instead:
the draw's box of the target is copied, and the shader does the rest of the software's fragment
from the depth test on. That covers a blend on a 16-bit framebuffer (each cut to 16 bits before
the next reads it), dither under a blend whose source term isn't made in the shader, the
absolute-difference op, two fixed colours, a doubled destination alpha (2 * Ad, 1 - 2 * Ad), a
blend whose two terms the GPU would round together where the software rounds each (or one term,
on a GPU whose blend unit rounds a product unlike the software: `init` draws two blends to find
out, and AMD's integrated Radeon rounds some a step low where NVIDIA's don't), the stencil
test and its operations (the alpha byte is the stencil; the pixels the stencil test fails, and
those it passes where depth fails, get passes of their own before the draw; a test every pixel
passes, whose operations keep the stencil or set it to zero or the reference, and none for pixels
depth fails, reads nothing: the shader writes that constant as alpha, unless the GPU's blend takes
the source alpha as a factor), logic ops and a
write mask that keeps part of a channel. A primitive whose triangles overlap each other is drawn
in runs that don't, each copying the target again, so each pixel reads what the triangle before
left, as the software's do (counted in `bpr_backend_report`). With MSAA the samples are resolved
into the picture first and the shader reads that, so at an edge it reads their mean; the rounding
refinements (16-bit cuts, dither, two terms rounded apart) are left to the fixed function there.

A mip level past 1024 texels, a projected vertex with q <= 0 and a primitive that reaches past
its target's stride (on the PSP it goes on into the next rows, which no GPU column maps to) are
drawn by the software, one primitive at a time: the target's picture goes to
VRAM, the software draws the primitive there, and the box it can cover goes back to the GPU before
the next GPU draw (counted in the same report). The GPU draws everything else. The GPU's depth
goes to VRAM first too, so the software tests against it. The depth buffer is loaded from VRAM
the same way (with MSAA, one depth for all of a pixel's samples):
when it is new, after such a primitive wrote depth, and after the CPU wrote there.
The depth tested and written is the software's: z interpolated screen-linear and rounded to 16
bits in the shader (at the PSP's size, from the software's barycentrics). The GPU's own depth
interpolation is coarser (about a tenth of a unit off), which turned strict tests (GREATER, LESS)
between near-equal depths, as along an edge two primitives share, the other way on single pixels.
With MSAA the GPU's own depth is kept, per
sample, so primitives that cross stay smooth; what is read back is the rounded one beside it. Each
flush's vertices and uploads go through one transfer buffer kept from flush to flush, and a draw
sets only the scissor, blend constants, uniforms and texture that differ from the draw before;
together these made a headless walk through Persona's dungeon, GPU only, about 12% faster.

Before `init`, `bpr_backend_options(scale, msaa, full_colour)` sets the picture's size (1 to 8
times the PSP's, or 0 for enough to cover the display's height), multisample anti-aliasing (2, 4
or 8 samples, fewer if the GPU can't; if a game's worth of targets doesn't fit in GPU memory, `init`
lowers MSAA, then the scale, and says so) and full colour (no dithering or 16-bit rounding). With
MSAA the samples are resolved into the picture once, when something reads it (the window, a
check, a copy-back, a draw that reads its target), not after every batch. VRAM
stays at 1x; VRAM the CPU wrote is drawn into the scaled target nearest-neighbour. Above 1x a line is one straight quad, a PSP pixel wide across its minor
axis, rather than PSP-sized steps (`bpr_line_smooth`); points stay one PSP pixel. When scaled, `BPR_CHECK` compares each scale x scale block's mean with
the software pixel, so edges differ (a mean of about 0.7 in Persona's dungeon at 2x and 4x).

`bpr_backend_textures(pack, dump)`, also before `init`, loads a texture replacement pack in
PPSSPP's format: a folder with `textures.ini` (or `textures.zip`, which wins over the folder) and
images named by hash, keyed the way PPSSPP keys them (address, size and palette, then a quick,
xxh32 or xxh64 hash of the texture's bytes), so a pack made for PPSSPP works unchanged. Images may
be PNG, DDS (BC1, BC2, BC3, BC7), KTX2 (Basis ETC1S or UASTC) or ZIM. `[hashes]` with its
wildcards, ignore entries and mip levels (`hash_1` to `hash_11`, or the levels inside a DDS or
KTX2 file), `[hashranges]`, `[filtering]`, `[reducehashranges]`, the `[games]` override
(`bpr_backend_game` gives the disc ID) and the options `video` and `skipLastDXT1Blocks128x64` /
`128x128` are read. A replaced texture's levels are drawn on the GPU, trilinear, whatever mip
levels the game set; one hashed over a `[hashranges]` part is padded with transparent black to
the whole texture, each of its levels alike. Pack images are kept on the GPU within a budget,
`BPR_PACK_MB` (512 by default, 0 for no limit): over it, the images drawn longest ago are let go
(never one drawn this frame or the last) and loaded again when next drawn; the report counts
them. Textures a video was decoded into (below) are left alone unless the
pack sets `video`. `dump` saves each decoded texture as a PNG under the name a pack would give
it. The rules were learned from PPSSPP's texture replacer and written fresh (`src/texpack.c`,
`src/image.c`); xxHash is written from its published spec. The hashes match PPSSPP's and
xxHash's reference code on test inputs, and with Persona every texture PPSSPP dumped gets the same name.

A host that decodes videos itself reports each frame with psprecomp's `psp_render_video(addr,
size)` (the backend's `video` entry). Textures read from there count as a video's for 4 frames:
a pack leaves them alone unless it sets `video`, and above 1x they are drawn with Catmull-Rom
bicubic filtering rather than stretched nearest or bilinear.

The platform layer (`include/bpr/platform.h`, `src/platform.c`) replaces psprecomp's Win32
window. The window lives on the process's main thread, as macOS requires, so the host runs the
game on a thread of its own: `bpr_window_open` opens the window on the main thread, the host
starts the game's thread, then `bpr_window_run(quit)` runs the window there until it is closed or
`quit` returns nonzero. `bpr_window_closed` can be asked from any thread.

The window reads the game's front buffer (`psp_display_read`) and draws it through SDL's GPU API
(Direct3D 12, Vulkan or Metal), scaled with the PSP's aspect. It presents a picture only when the
game shows a new one (`psp_display_vblanks` changed; every refresh with frames in between,
below), with vsync, so a variable-refresh display follows the game's frame rate; window changes and a stalled game still redraw every 100 ms. With `BPR_PACING=1`, closing
the window prints the time between presents (a count per millisecond) and the vblanks that
passed with no picture of their own, to check frame pacing. The
same thread turns the keyboard and a gamepad into sceCtrl input (`psp_ctrl_set`); gamepads are
mapped by position (south = Cross), and the full table is in `platform.h`. F11 turns borderless
fullscreen on and off, Alt+Enter exclusive fullscreen (at the desktop's mode). F2 cycles three
filters: sharp bilinear (the default: a nearest copy at the largest whole multiple that fits,
then linear to the window), nearest and linear. `bpr_audio_start` plays 16-bit stereo through SDL3, pulling samples from a host
callback.

`bpr_backend_smooth(1)`, before `init`, turns on frames in between, so a display faster than the
game's frame rate gets a new picture at every refresh. Each frame the game shows is recorded:
every primitive's draw state, input vertices and matrices. A present keeps a frame only when new
primitives were drawn into the target it shows, so a game showing a buffer again changes nothing.
The window then presents at every refresh and draws the newest frame again for that moment
(`src/frames.c` holds the maths, tested without a GPU in `test_frames`):
- With a host camera hook (`bpr_backend_camera(capture, move)`): `capture` runs on the game's
  thread as each frame is shown and says whether the camera is moving by a rule the host knows,
  saving up to `BPR_CAMERA_STATE` (256) bytes; `move` runs on the window's thread and gives the
  VIEW the game drew with and the one for t game frames later. 3D primitives drawn with that view
  are drawn through the moved one, with no delay; 2D stays as drawn. When a move has just ended,
  the last frame is held rather than going back.
- Without a hook, each primitive is drawn between its place in the last two frames, so the
  picture runs one game frame late. Primitives are paired by vertex address, type and vertex
  count, then by order. World, view and projection blend: rotation by quaternion slerp, scale
  and translation linearly. 2D vertices move linearly unless one jumps more than 64 pixels. A
  matrix that moves more than 2000 units or turns more than 0.75 between frames counts as a cut
  and is not blended.

A frame that begins by covering the 480 columns shown (clear sprites, or VRAM the CPU wrote) is
drawn again from black. A frame that repaints only part of its buffer is drawn again from a copy
of the buffer taken before its first primitive (not with MSAA, whose samples can't be copied:
such a frame is shown as the game drew it). A frame with a primitive the software drew is not
kept, since a redraw would leave that primitive out. A kept frame must still see the textures it was drawn with, so while
smoothing is on, texels that change (and VRAM snapshots) go into a new GPU buffer, and the old
one is released three kept frames later, when no kept frame can name it. `bpr_backend_report`
counts both.

Fog is computed again for a primitive drawn through other matrices (psprecomp's `psp_xform`
carries FOG1 and FOG2). To check it headless, `BPR_REDRAW_CHECK=1` (which turns smoothing on)
draws each shown frame again as it was (into a picture of its own, never shown in the window)
and compares it with the game's picture, which should match exactly, and compares a frame the camera hook moved on by one game frame with the game's
next one. `BPR_REDRAW_DIR=<folder>` (the folder must exist) with `BPR_CHECK_FROM=<frame>` saves
40 frames as PPM: `fNNNNNN_game` as the game drew it, and `fNNNNNN_half` (or `_half_cam` when the
camera hook moved it) half a frame later.

## Planned

1. Presenter (done): an SDL3 window showing the software rasterizer's frames, scaled. See
   the platform layer above.
2. GPU drawing at native resolution through SDL3's GPU API (done): GE texture functions,
   blending, alpha test, fog, dithering, depth, culling, CLUT textures, a texture cache, VRAM
   framebuffers as render targets. Checked against the software rasterizer frame by frame.
3. Beyond the PSP: higher internal resolution, anti-aliasing, full colour output and
   PPSSPP-format texture packs (done); anisotropic filtering.
4. Smooth frame rates: in-between frames from interpolated camera and object matrices, or from
   a host's camera hook, for games whose logic runs at 30 or 60 fps (in place, opt-in:
   `bpr_backend_smooth`).
5. The rest of the GE, for games that use it (done): stencil, colour test, logic ops, write
   masks, skinning, block transfers, mip levels, texture projection and environment mapping are
   in psprecomp's software rasterizer. The colour test, environment mapping, texture projection,
   mip levels (slope mode too), the stencil, logic ops and write masks are drawn on
   the GPU; the rest is drawn here through the software, a primitive at a time. Bezier and spline patches reach the backend as triangles, lines or points. Each was added to the
   software rasterizer first (its `docs/RENDERER.md`, "Later GE features"), then here.

## Building

```
git clone --recursive https://github.com/vVKamiVv/BaiserPortableRenderer.git
cmake -S BaiserPortableRenderer -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

psprecomp comes in as a submodule (`external/psprecomp`). `baiser` calls psprecomp's software
backend, texture decoder, `psp_display_read` and `psp_ctrl_set`, so a host links psprecomp as
well. To build against another psprecomp checkout, set `BPR_PSPRECOMP_DIR`.

The option `BPR_SDL3` (on by default) builds `baiser`. The first configure fetches SDL3
(release-3.4.22) from [libsdl-org/SDL](https://github.com/libsdl-org/SDL) and links it
statically, so it needs internet; so do miniz, bcdec and Basis Universal, which every build
fetches. `-DBPR_SDL3=OFF` builds `baiser_prims` alone. The tests are
`test_backend` (primitives to triangles and lines, no GPU), `test_texpack` (texture-pack
hashes, keys, `textures.ini` and `textures.zip` lookups, levels, `[games]`, DDS and ZIM images), `test_frames` (matrix blending, drawing a primitive
again through other matrices, pairing primitives across frames) and, with SDL3, `test_platform`
(letterbox maths and stick mapping; it opens no window).

The compiled shaders are checked in (`src/shaders/`). After changing `shaders/ge.hlsl` or
`shaders/texels.hlsl`, regenerate them with `python tools/shaders.py dxil` (DXC from the Windows
SDK) and `python tools/shaders.py spirv` (glslangValidator, which newer glslang releases ship as
`glslang`); `--dxc` and `--glslang` give a tool's path.

CI (`.github/workflows/ci.yml`) builds and runs the tests on Windows and Ubuntu runners. A macOS
runner passed once (commit dd253e0) and is left out for now.
On Linux, SDL3 needs the X11, Wayland and audio dev packages listed there.

## Licence

MIT. See [LICENSE](LICENSE). psprecomp is MIT as well (copyright sp00nznet). Texture-pack
images are read with [miniz](https://github.com/richgel999/miniz) (MIT),
[bcdec](https://github.com/iOrange/bcdec) (MIT) and
[Basis Universal](https://github.com/BinomialLLC/basis_universal)'s transcoder (Apache-2.0)
with the [zstd](https://github.com/facebook/zstd) decoder it bundles (BSD), fetched at
pinned versions when CMake configures.

The GE's behaviour and the texture-pack format follow
[PPSSPP](https://github.com/hrydgard/ppsspp), read as a reference and written fresh: no PPSSPP
code is in this repository. xxHash is written from its
[published spec](https://github.com/Cyan4973/xxHash/blob/dev/doc/xxhash_spec.md).
