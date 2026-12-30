# BaiserPortableRenderer

A GPU renderer for PSP static recompilations built on
[psprecomp](https://github.com/vVKamiVv/psprecomp). It draws what the PSP's graphics chip (the GE)
was asked to draw, on Direct3D 12, Vulkan or Metal, at the PSP's resolution or up to 8 times it, and
checks itself frame by frame against psprecomp's software rasterizer.

**[Website](https://vvkamivv.github.io/BaiserPortableRenderer/)**: the demos as videos, sliders to
compare the PSP's resolution with 4x, MSAA, anisotropic filtering, a texture pack, texture
upscaling, widescreen and the CRT look, and the reverb's recordings.

> **Work in progress.** The GPU backend and the SDL3 window, input and audio are in place and
> drive [Persona's recomp](https://github.com/vVKamiVv/persona-psp-recomp). Other games' recomps
> are being tested with it (see [Tested with games](#tested-with-games)). The latest release is
> [v0.3.4](CHANGELOG.md); until 1.0 a minor version may still change the API.

**No game data is in this repository.** The renderer draws what a host's recomp hands it; its
tests use no game files.

## Demo

`bpr_demo` (in [demo/](demo/)) is an original scene drawn the way a recomp draws: GE primitives,
draw states and matrices handed to the backend, with psprecomp's software rasterizer running
beside it under `BPR_CHECK`. Stone floor with mip levels and fog, lit cubes, a see-through
crystal and additive particles; the camera makes one turn round it. Watch it, and
compare it side by side, on the [website](https://vvkamivv.github.io/BaiserPortableRenderer/).

| | |
|---|---|
| ![The demo zoomed from the whole frame to single pixels at 3840 x 2176](docs/media/4k.gif) | ![The demo at 4x with 4x MSAA](docs/media/demo.gif) |
| **4K**: 3840 x 2176 (8x) with 4x MSAA, zoomed in to the frame's own pixels | The scene at 4x with 4x MSAA |
| ![The PSP's resolution against 4x with MSAA, magnified](docs/media/resolution.gif) | ![Original textures against a texture pack](docs/media/texture-pack.gif) |
| The PSP's 480 x 272 against 4x with 4x MSAA, magnified | Original textures against a texture pack in PPSSPP's format at 8 times the width and height |

![The GPU's frames, the software rasterizer's and their difference](docs/media/exact.gif)

At the PSP's resolution the GPU's frames in this recording equal the software rasterizer's pixel for
pixel: the difference, times 32, stays black for the whole turn. The status table below names the
one known exception.

## Status

| Area | State |
|---|---|
| GPU drawing at the PSP's size | Done. Without MSAA, full colour, anisotropic filtering or a texture pack, exact against the software rasterizer in the demo and the games' checked scenes on an NVIDIA GPU with Direct3D 12. One known exception: on AMD's integrated Radeon with Direct3D 12, 30 of the demo's 120 frames differ in 1 to 4 bytes each, by at most 4 of 255 |
| Higher resolution, MSAA, full colour | Done: up to 8x, 2 to 8 samples, no dithering or 16-bit rounding (`bpr_backend_options`) |
| Anisotropic filtering | Done: up to 16 samples (`bpr_backend_anisotropy`) |
| Frames in between | Done, opt-in (`bpr_backend_smooth`): a frame drawn again matches the game's exactly; one moved on by a camera hook differs from the game's next by a mean of 0.1 to 0.8 per colour channel (0 to 255) |
| Widescreen | Done, opt-in (`bpr_backend_widescreen`, `BPR_WIDE`): 3D squeezed through its transform so more of the scene fits, the window stretching it to its own aspect (21:9, 32:9); 2D kept at the PSP's aspect in the middle, or at the screen's edges (`bpr_backend_widescreen_hud`, `BPR_WIDE_HUD`). Off under `BPR_CHECK` |
| Post-processing | Done, opt-in, in the window only (`bpr_window_post`, `BPR_POST`, F3): FXAA (without MSAA), contrast-adaptive sharpening, a CRT or an LCD look. VRAM and the backend's picture are untouched |
| Texture upscaling | Done, opt-in (`bpr_backend_upscale`, `BPR_UPSCALE`): the game's textures 2 to 4 times larger without a pack, through an edge-directed filter in the manner of xBR written for this library, on worker threads; a pack's images win. Off under `BPR_CHECK` |
| Geometry-aware reverb | Complete for now, opt-in (`bpr_backend_room`, `bpr_reverb`): a reverb set by the room the camera sees, fed by psprecomp with the reverb sends a game gives its SAS voices (`psp_sas_set_effect`); tried in local Monster Hunter Freedom Unite and God of War: Chains of Olympus builds, not yet shipped in a game |
| Texture packs | PPSSPP's format, unchanged: PNG, DDS, KTX2 and ZIM images, hash ranges, mip levels, per-game files |
| The rest of the GE | Stencil, colour test, logic ops, write masks, mip levels, texture projection and environment mapping drawn on the GPU; the few cases it can't draw go through the software, one primitive at a time |
| Reading the GPU's pictures | Textures over pictures and depth the GPU drew are built on the GPU; copy-backs to guest VRAM only when the CPU side reads |
| Window, input, audio | SDL3: borderless and exclusive fullscreen, three filters, gamepads, 16-bit stereo audio |
| Platforms | Direct3D 12, Vulkan and Metal (DXIL, SPIR-V and MSL shaders; on Windows, Direct3D 12 first, then Vulkan when a Direct3D 12 device can't be made; Vulkan on Linux; Metal on macOS). Windows, Linux and macOS (Apple Silicon) build and pass the unit tests in CI; on macOS CI also runs `bpr_demo` on Metal (Apple's paravirtual GPU, with the compute shaders, draws that read their target and depth read-backs; no physical Mac has been tested) |

## Tested with games

The aim is a renderer any PSP recomp can use, covering the GE rather than any one game's needs.
Each game below ran with `BPR_CHECK`, which compares every GPU frame with the software
rasterizer's. The other games' recomps were run through a small adapter each, kept outside this
repository.

| Game | Recomp | Checked |
|---|---|---|
| Shin Megami Tensei: Persona | [persona-psp-recomp](https://github.com/vVKamiVv/persona-psp-recomp) | The renderer's home game: its title, hospital and a dungeon walk match on every pixel |
| Kingdom Hearts Birth by Sleep | [kh-bbs-recomp](https://github.com/dguillot-gh/kh-bbs-recomp) | 3D scenes: every frame matched |
| Monster Hunter Freedom Unite | [FreedomUniteRecomp](https://github.com/PateeerQ/FreedomUniteRecomp) | 3D scenes: every frame matched |
| Valkyria Chronicles II | [gallian-chronicles](https://github.com/amritadyne/gallian-chronicles) | Into a battle: every frame matched |
| Valkyria Chronicles 3 | [gallian-chronicles](https://github.com/amritadyne/gallian-chronicles) | 3D scenes: every frame matched |
| Phantasy Star Portable 2 Infinity | [PSP2I_Recomp](https://github.com/zmbkilla/PSP2I_Recomp) | The opening screens: every frame matched. Built on psprecomp, with Direct3D 11 and OpenGL renderers of its own, kept off VRAM for the check |

Phantasy Star Portable 2 Infinity's run was 1,320 frames; the other four games' runs went from
about 5,000 to 22,000 frames each. What they found was fixed in
the renderer, for every game:
- the Vulkan fallback when a Direct3D 12 device can't be made;
- pictures and depth over the same bytes copied back in draw order;
- a target's new layout handled on the GPU when its old one ran past VRAM's end;
- depth under a texture packed on the GPU instead of read back.

In Valkyria Chronicles II's battles the GPU path now waits on no read-backs (the worst frame took
12 ms).

## Using it

psprecomp walks a game's display lists, tracks the GE's state, transforms the geometry, and hands
each assembled primitive to a *backend* (`psprecomp/render.h`), which does the near-plane clipping:

| Part | Lives in |
|---|---|
| Display-list interpreter, vertex decoding, transform, lighting | psprecomp (`src/hle/ge.c`) |
| Software rasterizer (with near-plane clipping): the reference | psprecomp (`src/render.c`) |
| GE primitives to GPU triangles and near-plane clipping (no GPU code, unit-tested) | this repository (`baiser_prims`) |
| GPU backend, window, input, audio, presenter (SDL3) | this repository (`baiser`) |

A host calls `bpr_backend.init(480, 272)` and, if it succeeds, `psp_render_use(&bpr_backend)`;
`init` fails, and the host keeps the software backend, when no GPU takes DXIL, SPIR-V or MSL. The
window runs on the main thread (`bpr_window_open`, `bpr_window_run`) with the game on a thread of
its own, and host code that reads or writes VRAM itself reports it with `psp_render_vram_access`.
The options (resolution, MSAA, texture packs, frames in between) are set before `init`
(anisotropic filtering, widescreen, texture upscaling, the window's post-processing and the reverb
at any time), and
`BPR_CHECK=1` compares every frame with the software rasterizer's.

**[docs/usage.md](docs/usage.md)** covers it all in detail: linking with CMake, starting the
renderer, the window and the game's thread, VRAM the host touches, every option, widescreen and its
limits, post-processing, texture upscaling, the camera hook, the geometry-aware reverb, bringing up a new game with the check, reading `bpr_backend_report`'s line, and the environment
variables.

## How it works

### Targets and guest VRAM

The backend draws every primitive on the GPU into a render target per VRAM framebuffer, up to
512 x 1024 pixels as the software draws: the GE draws wherever its scissor reaches, not only the
480 x 272 a screen shows (a 512-wide target, a 512 x 512 texture drawn into). A target covers the
VRAM rows it has been drawn down to (272 at first), so its picture, copy-backs and the CPU writes
it watches stay within them, and the rows a primitive first reaches get VRAM's picture before the
GPU draws there, depth included. Its textures are 272, 512 or 1024 rows tall, growing when a draw
reaches past them. Before growing, the GPU's picture goes to VRAM so the taller texture can take
it back from there; at higher scales, that target loses its extra detail that once.

Guest VRAM gets the GPU's picture, reduced to 1x, only when something reads a framebuffer: the
game's CPU, a block transfer, a texture, a palette (CLUT) load, or a host screenshot (a host
reports its own reads and writes with `psp_render_vram_access`, before they happen). Only the box
the GPU drew into since is written, so VRAM elsewhere keeps what the CPU put there. What the CPU
writes goes back to the GPU, one box at a time; a write that covers part of a pixel, or rows begun
or ended part way, first gets the GPU's picture into VRAM, and so does a change of a framebuffer's
stride or format. A host whose CPU writes VRAM untrapped can find them by comparing VRAM with a
copy, put the old bytes back, report the write, then apply the changed bytes, so the GPU's
pictures there still go first.

Targets can share bytes (another stride or format over the same VRAM, as a texture drawn into a
buffer's rows). When another target was drawn over a target's bytes after it, that picture goes to
VRAM before the target is drawn into again, and the target takes the overlapped rows from there,
so both show what the PSP's one memory holds (counted in `bpr_backend_report`).

Depth goes back the same way: a read of a depth buffer (the CPU, a block transfer, a texture
decoded on the CPU, as a game reads its depth through VRAM's mirror at 0x04600000) first gets the
GPU's depth into VRAM, in the box the GPU wrote since, and so does a CPU write there before VRAM's
depth replaces the GPU's. A multisampled depth buffer can't be read back, so with MSAA every pass
also writes the depth as the software's at each pixel's centre into a colour target beside the
picture, and that is resolved and read instead (at an edge, its samples' mean).

### Pictures read on the GPU

What reads a picture the GPU drew without the CPU looking takes it from a copy of VRAM on the GPU
instead of waiting on a copy-back (`shaders/texels.hlsl`): a texture in one of the four direct
formats over such a picture, and a target given a new format or stride, as games reuse one buffer
for passes in different formats. The picture is packed into the copy as a copy-back writes it,
and the texture's texels (in its own format, which may differ from the picture's: Kingdom Hearts
Birth by Sleep reads its 16-bit pictures as 32-bit texels) or the target's new layout are decoded
from there. Depth the GPU drew under such a texture is packed into the copy as well, before the
pictures drawn after it, where the GPU can sample its depth buffers (elsewhere it is read back).
Where a picture and a depth buffer share bytes, the one drawn last ends on top.

The copy's pages go to guest VRAM only before something on the CPU side reads or writes there (a
reported access, a snapshot, a texture decoded on the CPU, the software drawing), so what lands
in VRAM is in the copy-backs' order. Swizzled, indexed and mip-mapped textures over such pictures
are still read back.

### Matching the software rasterizer

The GPU side follows the software rasterizer's rules rather than the GPU's own: the GE's 7/16
sample point, its sprite and line coverage, culling on 12.4 positions, flat shading from the last
vertex, near-plane cutting, and pieces for a primitive too long for one batch (`src/prims.c`);
per-pixel integer maths for the texture function, 1/16 bilinear weights, alpha test, fog, dither
and 16-bit framebuffer formats (`shaders/ge.hlsl`); and the colour test.

At the PSP's size without MSAA a pixel is the software's to the bit. Each triangle's vertices
carry the triangle as the software takes it, and the shader computes its barycentrics the same
way: integer edge functions at the sample point, times 1 / area in float (in 64 bits, made of two
32-bit words, for a triangle large enough to need them, as a quad reaching far past the screen
does). Colour, depth, fog, u, v and w follow from them in the software's order; a sprite's u and
v are its sums from the corner, and a division (perspective, texture projection) is rounded to
nearest as the CPU's, where the GPU's is only within 2.5 ulp. Which pixels a triangle covers is
the GPU's top-left rule, the same as the software's except in a sliver: the software decides an
edge is a right side with a truncated division, so a sample on an edge whose opposite vertex lies
within a subpixel of it can go the other way. Such a triangle is drawn as its pixel box, and the
shader keeps the pixels the software's edge tests pass. Drawn larger, the GPU interpolates.

The depth tested and written is the software's: z interpolated screen-linear and rounded to 16
bits in the shader (at the PSP's size, from the software's barycentrics). The GPU's own depth
interpolation is coarser (about a tenth of a unit off), which turned strict tests (GREATER, LESS)
between near-equal depths, as along an edge two primitives share, the other way on single pixels.
With MSAA the GPU's own depth is kept, per sample, so primitives that cross stay smooth; what is
read back is the rounded one beside it.

### Textures

Textures are decoded on the CPU by psprecomp and cached by address, format and CLUT contents,
their bytes hashed at a frame's first use and again after VRAM under them changes (a picture
copied back, a reported write), as when a game draws into a buffer and textures from it twice in
a frame. When the cache is half full, the textures not drawn in the last 60 frames are let go
(all of them, if that frees too little).

The game's mip levels are drawn on the GPU, each at its own size, and a CLUT4 texture's levels
with a palette each; the level, and the 1/16 step toward the next, is chosen per primitive as the
software chooses it, and in slope mode per pixel from the pixel's w, as the software takes it on
a triangle whose w varies. A projected texture (texture projection) is drawn on the GPU as well,
its u and v divided by q per pixel (per corner on sprites). A vertex whose q is 0 or below (past
the projector's horizon) keeps its w, and u, v and q go to the shader as they are, which divides
u and v by q per pixel: the same sums, without putting the vertex behind the eye.

### Pipelines

Each draw state the GPU needs (blending, depth test and write, write mask) is a pipeline, made
the first time a draw wants it. The driver keeps compiled shaders on disk, but after a driver or
renderer update that cache is empty and a new pipeline can take most of a second on Vulkan,
which shows as a stall the first time an effect appears. `bpr_backend_pipeline_cache(path)`
(opt-in, before init) keeps a list of the pipelines a game has made in a file; at the next start
a thread makes the listed ones in the background, taking the lock draws use only to look in the
table and to add one, so draws never wait for it; the backend's shutdown stops it. The list holds
up to 128, each key checked before use, and a damaged file or one from another version is started
afresh. The report gives the time spent making pipelines while drawing and at start: in the demo
at 2x with 4x MSAA on Vulkan with the driver's cache empty, 2.5 s while drawing without the list
and none with it.

### Blending, and drawing that reads the target

Depth test and blending are fixed function. A source factor that needs no destination is applied
in the shader with the software's rounding, and a dithered source term below 0 gets a second
pass, since a colour target can't hold a negative value. A doubled source alpha (2 * As,
1 - 2 * As, either side) goes out as the shader's alpha, which the target never keeps (its alpha
byte is the stencil's), so the GPU's source-alpha factor reads it exactly. On a 565 framebuffer,
which keeps no alpha, the destination's alpha is 0, as the software reads it.

What the fixed function can't draw as the software does reads the target in the shader instead:
the draw's box of the target is copied, and the shader does the rest of the software's fragment
from the depth test on. That covers:
- a blend on a 16-bit framebuffer (each cut to 16 bits before the next reads it);
- dither under a blend whose source term isn't made in the shader;
- the absolute-difference op, two fixed colours, and a doubled destination alpha (2 * Ad,
  1 - 2 * Ad);
- at 1x without MSAA, a blend whose two terms the GPU multiplies by a factor other than one or
  zero (the GPU rounds their sum once, where the software rounds each product), or one such term
  on a GPU whose blend unit rounds a product unlike the software (`init` draws two blends to find
  out; AMD's integrated Radeon rounds some products a step low, NVIDIA's GPUs don't);
- the stencil test and its operations: the alpha byte is the stencil; the pixels the stencil test
  fails, and those it passes where depth fails, get passes of their own before the draw. A test
  every pixel passes, whose operations keep the stencil or set it to zero or the reference, and
  none for pixels depth fails, reads nothing: the shader writes that constant as alpha, unless
  the GPU's blend takes the source alpha as a factor;
- logic ops, and a write mask that keeps part of a channel.

A primitive whose triangles overlap each other is drawn in runs that don't overlap. Each run
copies the target again, so each pixel reads what the triangle before it left, as in the software
(`bpr_backend_report` counts the runs). With MSAA, the shader reads the picture resolved from the
samples, so at an edge it reads their mean.

Three cases read the target only without MSAA: a blend on a 16-bit framebuffer, dither, and a
blend that differs from the software's only in rounding. With MSAA, the GPU's fixed-function
blending draws them, without the software's 16-bit cut, dither or rounding. Above 1x without
MSAA, the first two still read the target, but the rounding case doesn't: edges and
interpolation already differ from the software's there, so a rounding step isn't worth a copy of
the target for every run. So above 1x or with MSAA, a blended picture that a game reads back as
data (a CLUT index, a colour key) can be a step off.

### What the software draws

A primitive that reaches past its target's stride goes on into the next rows on the PSP. The GPU
draws it once for each stride it reaches, moved back a stride and down a row each time and cut
to the stride, with the dither matrix taken at the pixel's place before the move.

A few cases are drawn by the software, one primitive at a time: a mip level past 1024 texels (or
more than 7 levels; only out-of-range registers reach it), and, past the stride, a primitive as
wide as the stride or wider (its copies would land on the same bytes, where the software's row
order decides), one with a vertex behind the eye, or one using depth of another stride. None of
the game runs logged reaches them. The target's picture goes to VRAM, the software
draws the primitive there, and the box it can cover goes back to the GPU before the next GPU draw
(counted in the same report). The GPU draws everything else. The GPU's depth goes to VRAM first
too, so the software tests against it. The depth buffer is loaded from VRAM the same way (with
MSAA, one depth for all of a pixel's samples): when it is new, after such a primitive wrote depth,
and after the CPU wrote there.

Each flush's vertices and uploads go through one transfer buffer kept from flush to flush, and a
draw sets only the scissor, blend constants, uniforms and texture that differ from the draw
before; together these made a headless walk through Persona's dungeon, GPU only, about 12% faster.

### Checking

`BPR_SOFTWARE=1` has psprecomp's software rasterizer draw every primitive into VRAM as well, so
VRAM stays exact, at the cost of drawing everything twice. `BPR_CHECK=1` does that and checks every
GPU frame against the software one over all the target covers (its stride by the rows drawn),
logging the difference. It compares each picture and depth buffer copied back with VRAM, the
software's, instead of writing it, as well as each picture and depth buffer taken into the GPU's
copy of VRAM. `bpr_backend_report` counts them, with the time spent waiting on read-backs, the
check's own included. When scaled, `BPR_CHECK` compares each scale x scale block's mean with the
software pixel, so edges differ (a mean of about 0.7 in Persona's dungeon at 2x and 4x), and a
blend can be a rounding step off.

### Resolution and MSAA

`bpr_backend_options(scale, msaa, full_colour)` sets three things. `scale` is the picture's size:
1 to 8 times the PSP's, or 0 for enough to cover the display's height. `msaa` is multisample
anti-aliasing: 2, 4 or 8 samples, fewer if the GPU can't. `full_colour` turns off dithering and
16-bit rounding. If a game's worth of targets doesn't fit in GPU memory, `init` lowers MSAA, then
the scale, and says so. With MSAA the samples are resolved into the picture once, when something
reads it (the window, a check, a copy-back, a draw that reads its target), not after every batch.
VRAM stays at 1x; VRAM the CPU wrote is drawn into the scaled target nearest-neighbour. Above 1x a
line is one straight quad, a PSP pixel wide across its minor axis, rather than PSP-sized steps
(`bpr_line_smooth`); points stay one PSP pixel. Without MSAA a triangle is moved a sixteenth of a
PSP pixel, so the GPU's pixel centre is where the software samples. With MSAA the samples decide
coverage, so triangles stay where the GE puts them: a shape's edge on a pixel boundary stays
sharp, and where two meet, as in a movie or a screen drawn in strips, no seam shows.

Above 1x a 2D draw that maps the game's own texture one texel to one PSP pixel (text, menus,
logos; `bpr_one_to_one`) takes the nearest texel, even when the game asks for bilinear filtering.
At the PSP's size the filter has almost nothing to blend there (a sixteenth, from where the PSP
samples). Between the PSP's pixels it would reach past the sprite into the texels beside it, such
as a font's next glyph or a tile's far side, and draw a line at every edge. Stretched or rotated
sprites, a texture pack's images and videos keep their filtering.

Filtering can also draw a line along the edge of a sprite cut from a texture sheet (many pictures
in one texture). Above 1x, the pixels at the edge sample nearer to it than the PSP's outermost
pixel does, and take more of the next picture's texel, up to half of it. So for a pixel nearer
the edge than the PSP's outermost sample, BPR also reads the texture at that sample's place and
keeps the more transparent of the two results. That place is where the PSP samples (a sprite's
pixel centre, 7/16 into the pixel for a triangle), or half a texel inside the edge if that is
nearer the edge. The half texel is measured in the coarsest mip level sampled, a texture pack's
levels included; with anisotropic filtering on, half a pixel of the scaled picture is added. A
sprite then shows no more of the texels past a transparent edge than at 1x. Opaque tiles and
strips still meet as before, since both samples have the same alpha. This covers sprites (the
GE's rectangle primitive) and 2D (through-mode) triangles with two sides along the axes, such as
each half of a 2D quad, without texture projection, when the draw uses the texture's alpha and is
not a video. 1x, slanted 2D triangles and 3D draws are unchanged.

`bpr_backend_anisotropy(samples)` (1 to 16, from any thread at any time, taking effect from the
next draw) turns on anisotropic filtering. Where a linearly filtered texture is seen at a slant,
each pixel takes up to that many samples along its long run of texels, and the mip level comes
from the run's short side (or the run's length over the samples, if that is longer): a texture
pack's levels use it as it is, and the game's own levels are never coarser than it. Floors and
walls toward the horizon stay sharp instead of blurring. Nearest filtering and video frames are
left as they are. 1, the default, draws what the PSP draws; above 1, `BPR_CHECK` logs the
difference from the software.

### Widescreen

The PSP's 480 x 272 is already about 16:9, so widescreen is for wider displays.
`bpr_backend_widescreen(max_aspect)` (from any thread at any time; at most 8, 0 off, the
default), or `BPR_WIDE=<aspect>` for a host with no setting of its own, draws at the window's
aspect when that is at least 3% wider than the PSP's, up to the maximum; headless, at the maximum.
VRAM, targets and textures stay as they are: in a full-width buffer the game shows, 3D in
perspective is squeezed toward the screen's middle through its transform, so what lay past the
PSP's edges comes into the 480 columns, and the window stretches the picture back out. 2D drawn
over it (a HUD) is squeezed about the middle too, so it keeps the PSP's aspect, in the middle; a
fade or overlay across the whole width is left as it is. A colour clear or an opaque picture over
the whole screen, or a movie frame the CPU writes, starts the buffer over at the PSP's aspect
until 3D comes again; a whole-screen opaque copy of a frame shown, or the CPU copying a wide
picture, keeps that frame's aspect. `bpr_backend_screenshot` stretches the picture as the window
does. It is off whenever the software draws (`BPR_CHECK`, `BPR_SOFTWARE`).

`bpr_backend_widescreen_hud(BPR_HUD_EDGES)` (from any thread at any time), or
`BPR_WIDE_HUD=edges`, is for a game whose HUD hugs the screen's edges: a 2D draw wholly in the
left or right 40% of the screen is pinned to that edge of the wider screen, and the rest stays in
the middle. It is opt-in (`BPR_HUD_MIDDLE` is the default) because 2D drawn over the 3D (particles
drawn as sprites) moves with it, and a line of text drawn a letter at a time across the 40% mark
comes apart.

Tried headless in Monster Hunter Freedom Unite at 2.37 (more of the house on both sides, the
dialogue box keeps its shape) and in Kingdom Hearts Birth by Sleep in a window at 21:9. The game
still culls what lies outside its own view, so objects at the sides can be missing or pop in; a
game that draws its scene off screen and copies it gets none; HUD elements anchored to the PSP's
edges end up toward the middle unless the host picks `BPR_HUD_EDGES`.
[docs/usage.md](docs/usage.md#widescreen) lists the rest.

### Texture packs

`bpr_backend_textures(pack, dump)` loads a texture replacement pack in PPSSPP's format: a folder
with `textures.ini` or hash-named images alone (or `textures.zip`, which wins over the folder and
needs `textures.ini`), keyed the way PPSSPP keys them (address, size and palette, then a quick,
xxh32 or xxh64 hash of the texture's bytes), so a pack made for PPSSPP works unchanged.
`bpr_backend_texture_packs(dirs, n)` loads several at once, `dirs[0]` first: each pack keys a
texture with its own `textures.ini` settings, and the first pack with a replacement wins, so packs
can be layered.

- Images may be PNG, DDS (BC1, BC2, BC3, BC7), KTX2 (Basis ETC1S or UASTC) or ZIM.
- `[hashes]` with its wildcards, ignore entries and mip levels (`hash_1` to `hash_11`, or the
  levels inside a DDS or KTX2 file), `[hashranges]`, `[filtering]`, `[reducehashranges]`, the
  `[games]` override (`bpr_backend_game` gives the disc ID) and the options `video` and
  `skipLastDXT1Blocks128x64` / `128x128` are read.
- A replaced texture's levels are drawn on the GPU, trilinear, whatever mip levels the game set;
  one hashed over a `[hashranges]` part is padded with transparent black to the whole texture,
  each of its levels alike.
- Pack images are kept on the GPU within a budget, `BPR_PACK_MB` (512 by default, 0 for no
  limit): over it, the images drawn longest ago are let go (never one drawn this frame or the
  last) and loaded again when next drawn; the report counts them.
- Textures a video was decoded into (below) are left alone unless the pack sets `video`.
- `dump` saves each decoded texture as a PNG under the name a pack would give it (with several
  packs, under the first one's settings).
- A pack is read as untrusted input: file sizes, image sizes, how far a PNG's data may inflate,
  KTX2 levels and the entries per `textures.ini` section are capped, and file names must stay
  inside the pack. An image over a limit is logged and not used. A `textures.zip` that exists but
  can't be read refuses the whole pack. [docs/usage.md](docs/usage.md#options) gives the limits.

The rules were learned from PPSSPP's texture replacer and written fresh (`src/texpack.c`,
`src/image.c`, `src/ktx2.cpp`); xxHash is written from its published spec. The hashes match
PPSSPP's and xxHash's reference code on test inputs, and with Persona every texture PPSSPP dumped
gets the same name.

### Texture upscaling

`bpr_backend_upscale(factor)` (from any thread at any time; 2 to 4, 0 or 1 off, the default), or
`BPR_UPSCALE=<factor>` for a host with no setting of its own, draws the game's textures, every mip
level, `factor` times larger each way without a texture pack (`src/upscale.c`). The filter is
edge-directed in the manner of xBR and written for this library (xBRZ's own code is GPL and is not
used): diagonal edges are smoothed and gradients blend smoothly, while straight edges and text stay
as sharp as the game drew them. Where alpha varies, transparent texels add no colour; a texture of
one alpha throughout keeps its RGB as it is. A change of factor decodes every texture again. It is
off whenever the software draws (`BPR_CHECK`, `BPR_SOFTWARE`).

Worker threads filter the textures as they are decoded (a quarter of the cores, 1 to 4), so the
game's thread never waits for the filter: a texture is drawn at the game's size until its job
comes back, and the result goes in at the next present (or 100 ms after the last present, for a
host that presents rarely). One rewritten within 60 frames of its last decode is drawn at the
game's size and filtered once it has held still for 30 frames. At most 256 textures (256 MiB of
texels) wait for a worker; past that, a texture waits at the game's size. A texture pack's images
(a pack wins), videos, textures built on the GPU from pictures it drew or over a buffer it draws
into, textures drawn with a colour test (whose exact colours the filter's in-between ones would
miss), a texture past 16 MiB upscaled and any texture that would take the texture cache past 1 GiB
stay at the game's size. If no worker thread can be made, upscaling stays off (logged).
Kingdom Hearts Birth by Sleep at 3x with 3x upscaling and widescreen ran 4,206 game frames in 110 s
against 4,251 without either. [docs/usage.md](docs/usage.md#texture-upscaling) lists the limits.

### Videos

A host that decodes videos itself reports each frame with psprecomp's `psp_render_video(addr,
size)` (the backend's `video` entry). Textures read from there count as a video's for 4 frames:
a pack leaves them alone unless it sets `video`, and above 1x they are drawn with Catmull-Rom
bicubic filtering rather than stretched nearest or bilinear.

### Window, input and audio

The platform layer (`include/bpr/platform.h`, `src/platform.c`) replaces psprecomp's Win32
window. The window lives on the process's main thread, as macOS requires, so the host runs the
game on a thread of its own: `bpr_window_open` opens the window on the main thread (before
`bpr_backend.init`, which then draws on the window's GPU device), the host starts the game's
thread, then `bpr_window_run(quit)` runs the window there until it is closed or `quit` returns
nonzero. `bpr_window_closed` can be asked from any thread.

Each `bpr_backend.present`, on the game's thread, sends the frame's draws to the GPU and then
waits until the GPU has finished the frame from two presents before, with a window or without. At
most two frames are then queued on the GPU: a GPU slower than the game holds the game back instead
of filling memory, and a GPU that keeps up never makes the game wait.

The window reads the game's front buffer (`psp_display_read`) and presents it through SDL's GPU
API (Direct3D 12, Vulkan or Metal), scaled with the picture's aspect (the PSP's, or wider with
widescreen). It presents a picture only when
the game shows a new one (`psp_display_vblanks` changed; every refresh with frames in between,
below), with vsync, so a variable-refresh display follows the game's frame rate; window changes and
a stalled game still redraw every 100 ms. With `BPR_PACING=1`, closing the window prints the time
between presents (a count per millisecond) and the vblanks that passed with no picture of their own,
to check frame pacing. `BPR_FULLSCREEN=1` opens the window in borderless fullscreen (`2`: exclusive),
for a launcher's fullscreen setting; F11 or Alt+Enter still leave it.

| Key | Does |
|---|---|
| F11 | Borderless fullscreen on and off |
| Alt+Enter | Exclusive fullscreen (at the desktop's mode) |
| F2 | Cycles three filters: sharp bilinear (the default: a nearest copy at the largest whole multiple that fits, then linear to the window), nearest and linear |
| F3 | Cycles the look: none (the default), CRT, LCD (below) |

The same thread turns the keyboard and a gamepad into sceCtrl input (`psp_ctrl_set`); gamepads
are mapped by position (south = Cross), and the full table is in `platform.h`.
`bpr_audio_start` plays 16-bit stereo through SDL3, pulling samples from a host callback, and
`bpr_audio_stop` stops it and closes the device. A second `bpr_audio_start` while sound plays
returns -1; to change the rate, stop first.

### Post-processing

`bpr_window_post(fxaa, sharpen, look)` (from any thread at any time), or `BPR_POST` for a host
with no setting of its own (comma-separated `fxaa`, `sharpen` or `sharpen=0..1`, `crt`, `lcd`),
adds the window's last passes over the picture (`shaders/post.hlsl`, `src/post.c`):

- FXAA, at the picture's own size before it is scaled, only while the backend draws without MSAA.
- Contrast-adaptive sharpening, 0 (off) to 1 (strongest), as the picture is scaled.
- A look (`BPR_LOOK_CRT`: scanlines for each PSP line and an aperture grille; `BPR_LOOK_LCD`: a
  pixel grid with each pixel's thirds tinted red, green and blue), which F3 cycles. At the PSP's
  size a look takes one colour per PSP line (CRT) or PSP pixel (LCD); a picture drawn at a higher
  scale keeps its detail under it. The LCD's cells stay square under widescreen. A look fades in
  from 2 window pixels per PSP pixel (none) to 4 (full).

All are off by default, and with all of them off the window draws exactly as before. They draw
only what the window shows: VRAM, the backend's picture and `bpr_backend_screenshot` stay as
drawn. `bpr_window_screenshot(w, h)` gives the picture as a w x h window would show it (bars,
filter and passes), drawn through the window's own path: it follows the window's filter (sharp
bilinear by default) and shows the game's frame, not the frames in between. If the passes can't be made,
the window draws the plain scale for the rest of the run. There is no SMAA.
[docs/usage.md](docs/usage.md#post-processing) has the details.

### Frames in between

Calling `bpr_backend_smooth(1)` before `init` turns on frames in between, so a display faster than
the game's frame rate gets a new picture at every refresh. Each time the game presents a target
with new primitives in it, BPR records that frame: every primitive's draw state, input vertices and
matrices. A present with no new draws (a game showing a buffer again) changes nothing. BPR keeps
the last two frames. The window presents at every refresh and redraws the newest kept frame for
that moment (`src/frames.c` holds the maths, tested without a GPU in `test_frames`):

- **With a host camera hook (`bpr_backend_camera(capture, move)`):** `capture` runs on the game's
  thread as each frame is presented. It reports whether the camera is moving by a rule the host
  knows and saves up to `BPR_CAMERA_STATE` (256) bytes of state. `move` runs on the window's
  thread. It writes `from`, the VIEW matrix the game drew its 3D world with, and `to`, the VIEW
  matrix `t` game frames later, or returns 0 to draw the frame as it is. BPR redraws the 3D
  primitives drawn with `from` as seen through `to`, with no one-frame delay. Other 3D primitives
  and all 2D primitives stay as drawn. When a camera move ends, BPR shows the newest frame as drawn
  until the next kept frame, rather than going back toward the older one.
- **Without a camera move (interpolation):** BPR pairs each primitive in the newer frame with one
  in the older frame and draws it between its two places, so the picture runs one game frame late.
  A primitive without a pair is drawn as in the newer frame. 3D primitives are paired by vertex
  address in PSP memory, primitive type and vertex count, then draw order. Their `world` and
  `view` matrices blend (rotation by spherical interpolation of quaternions along the shorter arc,
  scale and translation linearly, mirrors and shears element by element), and the projection
  blends element by element. If `world` or `view` moves 2000 units or more on an axis, or an
  element of its 3x3 rotation and scale part changes by 0.75 or more, BPR takes it as a cut and
  uses the newer frame's matrices.
- **2D primitives in interpolation** (through-mode draws, whose vertices are already in screen
  coordinates) are paired by their picture, not their position: primitive type, vertex count,
  texture address (0 when untextured or a clear), and every vertex's texture coordinates and
  colour. Distances are in PSP pixels. Copies of one picture (tiles, repeated letters) are paired
  in draw order, or shifted a few copies along when that lowers the median distance they moved, as
  when copies scroll on or off at the front. A copy whose first vertex moved more than 2 pixels in
  x or y keeps its pair only if the 2D primitive drawn just before or just after it in the newer
  frame moved by exactly the same offset. The letters of a line the game rewrites (a battle menu's
  help line) then don't slide to other copies' places, while a row or panel moving as one, or tiles
  wobbling by a pixel or two, still move. A 2D primitive at rest in the older frame (it had not
  moved since the frame before, or was new) whose first vertex then moves more than 8 pixels in x
  or y is drawn at its new place: a menu cursor or highlight jumping a row snaps instead of showing
  halfway between rows. A paired 2D primitive moves only when its picture is unchanged (the same
  texture contents, texture coordinates and colours) and no vertex moved more than 64 pixels. A
  texture update, an animation frame change, a fade, a scroll by texture coordinates or a larger
  jump is drawn as in the newer frame.

In both modes, a moved draw gets a new scissor box (the rectangle a draw can't write outside) from
its moved vertices, within the game's scissor, the target's stride and its rows. The box from the
game's frame ends at the right and bottom edges the draw's vertices reached there, so it would
clip the moved draw at its old edges. VRAM snapshots and draws that wrap past the target's stride
keep their recorded box. [docs/usage.md](docs/usage.md#frames-in-between-and-the-camera-hook)
gives the exact rules.

A frame that begins by covering the 480 columns shown (clear sprites, or VRAM the CPU wrote) is
drawn again from black. A frame that repaints only part of its buffer is drawn again from a copy
of the buffer taken before its first primitive (not with MSAA, whose samples can't be copied:
such a frame is shown as the game drew it). A frame with a primitive the software drew is not
kept, since a redraw would leave that primitive out, nor one with a 3D primitive drawn past its
stride, whose copies a camera can't move. A kept frame must still see the textures it
was drawn with, so while smoothing is on, texels that change (and VRAM snapshots) go into a new
GPU buffer, and the old one is released three kept frames later, when no kept frame can name it.
`bpr_backend_report` counts the frames kept, those that repaint only part of their buffer, the
redraws begun from that copy, and the buffers renewed.

Fog is computed again for a primitive drawn through other matrices (psprecomp's `psp_xform`
carries FOG1 and FOG2). To check frames in between, `BPR_REDRAW_CHECK=1` (which turns smoothing
on) draws each shown frame again as it was (into a picture of its own, never shown in the window)
and compares it with the game's picture, which should match exactly. It also compares a frame the
camera hook moved on by one game frame with the game's next one. With `BPR_REDRAW_CHECK=1`,
`BPR_REDRAW_DIR=<folder>` (the folder must exist; optional `BPR_CHECK_FROM=<frame>`, default 0)
saves 40 frames as PPM: `fNNNNNN_game` as the game drew it, and `fNNNNNN_half` half way from the
kept frame before (or `fNNNNNN_half_cam`, the camera hook's move half a frame on).

### Geometry-aware reverb

`bpr_backend_room(units_per_metre)` (opt-in, from any thread) keeps the opaque 3D triangles
(transformed, depth tested and written) drawn into the picture then shown, every fourth frame, in
world space, and keeps them across frames: a triangle drawn again is kept once, one that should
be in view but isn't drawn is let go (it moved or was taken away), one drawn once and not again
(a character, an effect) is let go, and one out of view stays, so the walls behind the camera
and the ceiling above it are still there. 128 rays from the camera in every direction go through
them (a grid, up to 100 m): a ray that meets floor (a surface facing up within 45 degrees) is
left out, as floor encloses nothing, and the rays that meet something give the room's size by
their mean distance. A ray that meets nothing counts as open where the game has shown that way;
one never in view counts by how much sky is open overhead (the rays within 45 degrees of up that
meet a surface facing down are a roof), so under a roof it counts as a wall the game hasn't drawn
(behind the camera) rather than as open. A model drawn with its origin at the eye (within a centimetre)
is a sky that follows the camera, not a room, and is left out (`bpr_room_at_eye`): God of War:
Chains of Olympus draws a dome a few metres round the camera with depth written, which would close
every ray. Openness and size give a decay time (Eyring's formula, one
absorption for every surface), and the estimate eases over a few frames. The reverb's level
follows the room constant (Sabine's reverberant field): a small closed room is loud, a big hall
quieter, open ground nearly dry.

Up is where each draw's world matrix takes its model's +y (as the PSP's games build their
models), weighted by triangles. A game that puts the camera in the world matrix (its view
identity, as Monster Hunter Freedom Unite does) draws a still room at new places as the camera
moves: the triangles drawn in two frames in a row, matched by their model space positions, give
the camera's move (the rigid move most of them agree on), and the frame is taken back by it. No
such move, or a frame of almost all new triangles, is a new place (a load, a cut), and what was
kept is let go. Until 32 triangles are kept the older estimate stands in: 16 x 9 points through
the screen, as rays from the camera would meet what the view shows.

`bpr_reverb(send, mix, frames, rate)` runs the sound a host sends to it (on the PSP, the voices
a game gives a reverb send) through a reverb in the manner of Freeverb, set by that room, and adds
it to the mix: no decay or all open, nothing. `src/acoustics.c` holds the estimate and the
reverb, tested without a GPU in `test_acoustics`. Past 32768 triangles a frame the rest are left
out, at most 65536 are kept (those drawn longest ago go first), and the decay stops at 8 s. The
rays are cast on a thread of their own ("bpr room", started at the first estimate and stopped
by the backend's shutdown); the drawing path only copies the frame's triangles and hands them over, and a
present that finds the last estimate still running waits for it, so every estimate is made in
order. The room reaches the reverb one estimate (four shown frames) after the frame it was
measured in. In MHFU's house (about 6,600 triangles drawn, 7,200 kept) that left 0.23 to 0.28 ms
on the drawing path per estimate, from 5.7 to 5.9 ms, with 5.0 to 5.4 ms on the room's thread. If
the thread can't be made, the estimate runs on the drawing path as before. `bpr_demo --audio`
shows it: a ping every half second in the open, then in a hall that closes round the scene
(below).

psprecomp has a reverb of its own, the PSP's nine types, used when no hook is set.
`psp_sas_set_effect(bpr_reverb)` runs this one in its place: it gets the reverb sends a game gives
its SAS voices, and the game's effect volume and on/off switches still apply to what comes back.
Tried in a local Monster Hunter Freedom Unite build (100 of its units to the metre): in the player's
house it reads about 6.6 m and 12% open (16% while the walls behind the fixed camera, never drawn,
still counted as open); in Pokke village 20 to 40 m and about half open (the sky, and the gaps
between buildings), with the reverb about 20 dB under the house's (10 dB before its level followed
the room constant), figures from a recorded play.

Tried also in a local God of War: Chains of Olympus build, whose runtime is its own (not
psprecomp): it links `src/acoustics.c` alone and hands it its opaque 3D draws and SAS mix. At about
one unit to the metre (from the size of its characters), the fields of its first level read 26 to
41 m and 60 to 77% open, its throne room 17 m and 12% open with a 1.6 s decay, and a hallway 10 m
and closed. The game never turns the SAS reverb on, so that test sends a share of the
sound effects (not the music) through it instead.

The feature is complete for now, opt-in and not yet shipped in a game. What it leaves open:

- The room the reverb hears is one estimate (four shown frames) behind the picture.
- Only what a game draws is known: directions a fixed camera never shows count by the roof
  overhead, so walls behind it under open sky (a walled yard) read as open.
- A host gives the game's units in a metre (measured, not read from the game), and decides what
  goes through the reverb when a game has no reverb sends of its own.
- Heard in recorded runs, not yet played with in a window.

## Roadmap

| Step | State |
|---|---|
| 1. Presenter: an SDL3 window showing the software rasterizer's frames, scaled | Done |
| 2. GPU drawing at the PSP's resolution: texture functions, blending, alpha test, fog, dithering, depth, culling, CLUT textures, a texture cache, VRAM framebuffers as render targets, checked against the software frame by frame | Done |
| 3. Beyond the PSP: higher resolution, anti-aliasing, full colour, anisotropic filtering, PPSSPP-format texture packs | Done |
| 4. Smooth frame rates: frames in between, from interpolated matrices and 2D positions or a host's camera hook, for games whose logic runs at 30 or 60 fps | In place, opt-in (`bpr_backend_smooth`) |
| 5. The rest of the GE: stencil, colour test, logic ops, write masks, skinning, block transfers, mip levels, texture projection, environment mapping | Done: each added to the software rasterizer first (its `docs/RENDERER.md`, "Later GE features"), then here. The colour test, environment mapping, texture projection, mip levels (slope mode too), the stencil, logic ops and write masks are drawn on the GPU; the rest through the software, a primitive at a time. Bezier and spline patches reach the backend as triangles, lines or points |
| 6. More games: recomps beyond Persona | Under way (see [Tested with games](#tested-with-games)) |
| 7. Geometry-aware reverb: rays from the camera against each frame's geometry give the room's size, openness and decay, for a reverb on the sound a game sends to it; opt-in, a module beside the renderer. Positional sound needs a game's own hooks and is not part of it | Complete for now, opt-in (`bpr_backend_room`, `bpr_reverb`, with psprecomp's `psp_sas_set_effect`); tried in local Monster Hunter Freedom Unite and God of War: Chains of Olympus builds, not yet shipped in a game (see [its limits](#geometry-aware-reverb)) |
| 8. The reverb's room estimate on a worker thread, off the drawing thread | Done: in Monster Hunter Freedom Unite's house, 0.23 to 0.28 ms on the drawing path per estimate, from 5.7 to 5.9 ms |
| 9. The last GE cases drawn through the software, one primitive at a time, drawn on the GPU | Done: projected vertices with q at or below 0 and primitives past a target's stride are drawn on the GPU; left to the software are mip levels past 1024 texels and, past the stride, primitives as wide as it, behind the eye or with depth of another stride, which none of the game runs logged reaches |
| 10. Widescreen, opt-in: a wider projection and viewport for 3D, with 2D kept at the PSP's aspect; the HUD needs a per-game setting | Done, opt-in (`bpr_backend_widescreen`, `BPR_WIDE`): 3D squeezed through its transform into a buffer the game shows, the window stretching it to its aspect; 2D kept at the PSP's aspect in the middle, or pinned to the screen's edges with `bpr_backend_widescreen_hud(BPR_HUD_EDGES)` (`BPR_WIDE_HUD=edges`), which a host sets per game. Tried in Monster Hunter Freedom Unite at 2.37 and Kingdom Hearts Birth by Sleep at 21:9 (see [its limits](#widescreen)) |
| 11. Post-processing, opt-in: sharpening, FXAA or SMAA where MSAA is off, CRT and LCD filters | Done, opt-in, in the window only (`bpr_window_post`, `BPR_POST`, F3): FXAA while MSAA is off, contrast-adaptive sharpening, a CRT and an LCD look; VRAM and the backend's picture untouched. SMAA is not done (see [its limits](#post-processing)) |
| 12. Upscaled textures without a pack: an xBRZ-style filter applied as textures are loaded | Done, opt-in (`bpr_backend_upscale`, `BPR_UPSCALE`): 2 to 4 times, every mip level, through an edge-directed filter in the manner of xBR written for this library (xBRZ's code is GPL and was not used), on worker threads, so the game's thread never waits for the filter. Kingdom Hearts Birth by Sleep at 3x ran at the same frame rate as without (see [its limits](#texture-upscaling)) |
| 13. VRAM's swizzled depth view (0x04200000 and 0x04600000), once a game is found that reads it | Planned |
| 14. Android and iOS, through SDL3's GPU layer (Vulkan and Metal) | Planned |

## Building

```
git clone --recursive https://github.com/vVKamiVv/BaiserPortableRenderer.git
cmake -S BaiserPortableRenderer -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

A port pins a release rather than following `main`: `git clone --recursive --branch v0.3.4 ...`,
a submodule checked out at the tag, or CMake's `FetchContent` with `GIT_TAG v0.3.4`. Releases
follow semantic versioning with `include/bpr/bpr.h` and `include/bpr/platform.h` as the contract: a
major version breaks a port's code, a minor one adds features, a patch only fixes. Before 1.0, a
minor version may also change the API; [CHANGELOG.md](CHANGELOG.md) says what each release changes.
`BPR_VERSION` in `include/bpr/bpr.h` gives the version built.

psprecomp comes in as a submodule (`external/psprecomp`). `baiser` calls psprecomp's software
backend, texture decoder, `psp_display_read` and `psp_ctrl_set`, so a host links psprecomp as
well. To build against another psprecomp checkout, set `BPR_PSPRECOMP_DIR`.

Building needs a C11 compiler and a C++17 compiler (for Basis Universal and `src/ktx2.cpp`). The
option `BPR_SDL3` (on by default) builds `baiser`. The first configure fetches SDL3
(release-3.4.22) from [libsdl-org/SDL](https://github.com/libsdl-org/SDL) and links it
statically, so it needs internet; so do miniz, bcdec and Basis Universal, which every build
fetches. `-DBPR_SDL3=OFF` builds `baiser_prims` alone.

On GCC and Clang (`clang-cl` too), CMake builds BPR's targets and `psprecomp` with
`-ffp-contract=off` (a host's own `psprecomp` target gets the same once the whole project is
configured), because the GPU matches the software rasterizer to the bit and fused multiply-adds
(as on ARM64) shift the software's results. A host that builds `psprecomp` outside CMake needs
the same flag.

`-DBPR_BUILD_DEMO=ON` builds `bpr_demo`, which runs without a window and saves each frame:

```
cmake -S BaiserPortableRenderer -B build-demo -DBPR_BUILD_DEMO=ON
cmake --build build-demo --config Release --target bpr_demo
bpr_demo <folder> [--frames N] [--scale N] [--msaa N] [--aniso N] [--wide A] [--upscale N] [--post LIST] [--shot WxH] [--full] [--paths] [--pack DIR] [--dump DIR] [--audio WAV] [--pipes FILE]
```

The folder must exist. Each frame is saved as `gNNNN.ppm`; with `BPR_CHECK=1`, the software
rasterizer's is saved beside it as `sNNNN.ppm`. `--wide A` turns on widescreen at aspect A
(such as 2.37) and saves each frame stretched to it (645 x 272 at 2.37). `--upscale N` draws the
textures N times larger through the upscaling filter (`bpr_backend_upscale`). `--post LIST`
(as `BPR_POST`: `fxaa`, `sharpen[=0..1]`, `crt`, `lcd`) turns on the window's passes, and each
frame is also saved as `wNNNN.ppm`, as a window of `--shot WxH` (1920 x 1080 by default) would
show it (`bpr_window_screenshot`); `--shot` alone saves it too. `--paths` also draws, each frame, a sprite through a
1024-wide view of the picture, which has no GPU target, so the software alone draws it, and the
paths a GPU picture takes back: a picture drawn off screen used as a texture, one texture over
the frame's last rows, the depth buffer and that picture (built by the compute shaders), an
absolute-difference blend and an XOR logic op (which read their target), a read of the depth
buffer after the frame (copied back), an image drawn as four triangle strips side by side (at
a scale with MSAA, their seams should match the picture without it), a dithered strip past a
64-wide target's stride and a projected triangle with one vertex's q below 0. The report at the end counts each. `--audio WAV` turns on
the geometry-aware reverb: for the second half of the loop a hall closes round the scene, a ping
every half second goes through the reverb, the sound is saved as 44.1 kHz stereo WAV, and the
room and the reverb's tail in each half are printed (in the open about 11 m, 96% open, a 0.1 s
decay and no tail; in the hall about 14 m, closed, 2 s). The demo hands the GE's transform over as
a game does (world positions, the camera in the view matrix).
`--pipes FILE` keeps the pipeline list there (a second run makes them at start).
`tools/demo_pack.py` makes the texture pack shown above from the demo's own textures at 8 times
their size (its header gives the steps).

| Test (target) | Covers |
|---|---|
| `backend` (`test_backend`) | Primitives to triangles and lines, which 2D draws map one texel to one pixel, which triangles get the sprite edge sampling above 1x, and the sprite corners it uses (no GPU) |
| `texpack` (`test_texpack`) | Texture-pack hashes, keys, `textures.ini` and `textures.zip` lookups, levels, `[games]`, several packs at once, DDS and ZIM images, the untrusted-input limits (paths outside the pack, a zip entry too large, a broken `textures.zip`, bad PNGs) |
| `frames` (`test_frames`) | Matrix blending, drawing a primitive again through other matrices, pairing 3D and 2D primitives across frames (copies of one picture scrolling on or off, rewritten text, tiles that wobble, a word moving as one), a 2D jump from rest drawn at its new place, when a 2D primitive moves (unchanged picture, within 64 pixels), and the scissor box for moved draws |
| `acoustics` (`test_acoustics`) | The geometry-aware reverb: the rays through a closed room, one without a roof, open ground (also seen by a camera pitched down 50 degrees), a street and far walls, a roofed room whose back the camera never sees (and the same without the roof); the kept triangles (drawn again, in and out of view, drawn once, NaN, a new place, past the cap), a camera the game puts in the world matrix that moves and turns, and 60,000 triangles' cost; the view's estimate: distances against a plane's exact ones, a closed box, open ground, both windings, off-screen, overflowing, NaN and degenerate triangles, the worst case's cost; the reverb's tail, its level (a small closed room far louder than a big half-open space), nothing with no decay or all open, bad rates and room values |
| `upscale` (`test_upscale`) | The upscaling filter: flat textures unchanged at every factor, a straight edge left sharp, a diagonal staircase smoothed, no colour from transparent texels, a gentle ramp smooth and rising, an alpha-0 texture's RGB kept, an odd factor on an odd, non-square size, bad sizes refused |
| `platform` (`test_platform`) | With SDL3: letterbox maths (a 21:9 picture too), stick mapping and `bpr_audio_start` refusing bad arguments (it opens no window or audio device) |

The generated shaders (`ge_dxil.h`, `ge_spirv.h` and the MSL source `ge_msl.h`, and the window's
`post_dxil.h`, `post_spirv.h` and `post_msl.h`) are checked in under `src/shaders/`. After
changing `shaders/ge.hlsl`, `shaders/texels.hlsl` or `shaders/post.hlsl`, regenerate them
with `python tools/shaders.py dxil` (DXC from the Windows SDK), `python tools/shaders.py spirv`
(glslangValidator, which newer glslang releases ship as `glslang`) and
`python tools/shaders.py msl` (HLSL to SPIR-V with glslang, then MSL source with SPIRV-Cross's
`spirv-cross`, with resource slots in SDL_GPU's Metal order); `--dxc`, `--glslang` and
`--spirv-cross` give a tool's path.

`python tools/shaders.py check` fails when a header in `src/shaders/` was not built from the
current `shaders/*.hlsl`: each header records a SHA-256 hash of its sources.

CI (`.github/workflows/ci.yml`) runs on pushes to `main` and on pull requests, with a token that
can only read the repository. One job runs `tools/shaders.py check`. The others build and run the
unit tests (which open no GPU device) on Windows, Ubuntu and macOS (Apple Silicon, `macos-15`)
runners. On macOS, CI also runs `bpr_demo`
with `--paths` on Metal (with `BPR_GPU_DEBUG=1`, which turns on SDL's GPU validation, off by
default): 60 frames under `BPR_CHECK`, every one equal to the software rasterizer's, then 30
frames at 2x with 4x MSAA and 16x anisotropic filtering, not compared with the software. Both
runs fail unless the report shows the GPU-side `--paths` draws ran on the GPU (nothing else left
to the software, runs that read their target, textures and depth taken from the GPU, depth
copied back each frame); the first also fails on a picture or depth copied back unlike the
software's. A third run, `--audio` for 120 frames, fails unless the hall has a reverb tail more
than three times the open field's and the WAV was written. A `--wide 2.37` run fails unless its
frames are saved at 645 x 272 and the middle 480 columns of its third frame match a plain run's,
which the plain frame stretched does not. A `--post fxaa,sharpen,crt --shot 960x544` run fails unless its
`wNNNN.ppm` is 960 x 544 and lit. The Metal device there is a virtual
one (Apple's paravirtual GPU); no physical Mac has been tested. On Linux, SDL3 needs the X11,
Wayland and audio dev packages listed there.

## Licence

[Mozilla Public License 2.0](LICENSE). A game can use the renderer whatever its own licence, closed
ones included: a changed file of the renderer is shared under the MPL with the build that uses it,
and a game that ships the renderer tells its players where its source is (a link to this
repository is enough). Releases up to 0.1.0 were MIT, and stay MIT for those copies.

The licence covers only the original code and documentation in this repository. It does not cover
the games it draws, their data, or any code generated from them, which remain the property of
their respective owners.

psprecomp is MIT (copyright sp00nznet). Texture-pack images
are read with [miniz](https://github.com/richgel999/miniz) (MIT),
[bcdec](https://github.com/iOrange/bcdec) (MIT) and
[Basis Universal](https://github.com/BinomialLLC/basis_universal)'s transcoder (Apache-2.0) with
the [zstd](https://github.com/facebook/zstd) decoder it bundles (BSD), fetched at pinned versions
when CMake configures.

The GE's behaviour and the texture-pack format follow
[PPSSPP](https://github.com/hrydgard/ppsspp), read as a reference and written fresh: no PPSSPP code
is in this repository. xxHash is written from its
[published spec](https://github.com/Cyan4973/xxHash/blob/dev/doc/xxhash_spec.md).
