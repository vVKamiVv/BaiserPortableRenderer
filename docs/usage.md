# Using BaiserPortableRenderer in a recomp

This document is for the developer of a PSP static recompilation built on psprecomp (the *host*).
It covers how the host draws with BaiserPortableRenderer (BPR): linking it, starting it, running
its window, reporting VRAM the host touches itself, setting its options, and testing a new game.

psprecomp is the recompilation runtime. Its GE interpreter walks the game's display lists and
hands each assembled primitive to a *render backend*. BPR is one such backend: it draws on the GPU
through SDL3's GPU API (Direct3D 12, Vulkan or Metal). psprecomp's own software rasterizer stays
in place as the fallback and as the reference BPR is checked against.

The API is in three headers:

| Header | What it declares |
|---|---|
| `include/bpr/bpr.h` | The GPU backend (`bpr_backend`) and its options |
| `include/bpr/platform.h` | The SDL3 window, input, audio and post-processing |
| `psprecomp/render.h` (in psprecomp) | The backend interface, `psp_render_use`, `psp_render_vram_access`, `psp_render_video` |

- [Terms used here](#terms-used-here)
- [Linking](#linking)
- [Starting the renderer](#starting-the-renderer)
- [The window and the game's thread](#the-window-and-the-games-thread)
- [VRAM the host reads or writes](#vram-the-host-reads-or-writes)
- [Options](#options)
- [Widescreen](#widescreen)
- [Post-processing](#post-processing)
- [Texture upscaling](#texture-upscaling)
- [Frames in between and the camera hook](#frames-in-between-and-the-camera-hook)
- [The geometry-aware reverb](#the-geometry-aware-reverb)
- [Testing a new game](#testing-a-new-game)
- [Reading the report](#reading-the-report)
- [Environment variables](#environment-variables)

## Terms used here

| Term | Meaning |
|---|---|
| GE | The PSP's Graphics Engine, the chip that runs display lists |
| Primitive | One GE draw: triangles, a strip, a fan, lines, points or sprites, with its vertices and state |
| VRAM | The PSP's 2 MB of video memory, as psprecomp emulates it in guest memory |
| Target | A framebuffer in VRAM the game draws into. BPR keeps a GPU texture for each one |
| Copy-back | BPR copying a target's GPU picture into guest VRAM, because something is about to read it. Each one waits for the GPU |
| Stride | A framebuffer's row width in pixels, as the game set it (GE_FBW) |
| Headless | Running with no window: frames are drawn and can be read or checked, nothing is shown |
| Scale | The multiple of the PSP's 480 x 272 BPR draws at |
| MSAA | Multisample anti-aliasing: several coverage samples per pixel, set with `bpr_backend_options` |
| FXAA | Fast approximate anti-aliasing: a single pass over the finished picture, set with `bpr_window_post` |
| Mip level | One of a texture's smaller copies, used when it is drawn small |
| Texture pack | A folder of replacement images in PPSSPP's texture-pack format |
| Disc ID | The game's product code, such as `ULUS10432` |
| sceCtrl | The PSP's controller library; the window feeds it through psprecomp's `psp_ctrl_set` |
| SAS | sceSasCore, the PSP's sound mixer library |

## Linking

BPR is a CMake project (CMake 3.20 or newer). The host adds it as a subdirectory, points it at
the host's own psprecomp checkout, and links the `baiser` target:

```cmake
set(BPR_PSPRECOMP_DIR ${CMAKE_SOURCE_DIR}/external/psprecomp CACHE PATH "" FORCE)
set(BPR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(path/to/BaiserPortableRenderer baiser)
target_link_libraries(my_game PRIVATE baiser)
```

| Target | What it is |
|---|---|
| `baiser` | The GPU backend and the SDL3 window, input, audio and presenter. Links SDL3 statically |
| `baiser_prims` | The parts with no GPU code: GE primitives to GPU triangles, texture-pack lookups, the texture upscaling filter, the frames-in-between maths and the reverb's room estimate. `-DBPR_SDL3=OFF` builds this target alone |

| CMake option | Default | Effect |
|---|---|---|
| `BPR_PSPRECOMP_DIR` | `external/psprecomp` (the submodule) | The psprecomp checkout. It must hold `include/psprecomp/render.h`, or configuring fails |
| `BPR_SDL3` | `ON` | Builds `baiser` (fetches SDL3). `OFF` builds `baiser_prims` alone |
| `BPR_BUILD_TESTS` | `ON` | Builds the tests (`ctest`) |
| `BPR_BUILD_DEMO` | `OFF` | Builds `bpr_demo`, a headless demo scene that saves each frame (also needs `BPR_SDL3`) |

Point `BPR_PSPRECOMP_DIR` at the psprecomp the host builds with, so both sides agree on the backend
interface. `baiser` calls psprecomp's software rasterizer, texture decoder, guest memory,
`psp_display_read` and `psp_ctrl_set`, so the host must link psprecomp as well.

Building needs a C11 compiler and a C++17 compiler (for Basis Universal and `src/ktx2.cpp`). The
first configure downloads SDL3, miniz, bcdec and Basis Universal with Git, each pinned to a
commit, so it needs Git and internet access. Nothing else is needed at run time: the compiled
shaders are part of the library.

On GCC and Clang (including `clang-cl`), BPR's CMake builds BPR's targets and the `psprecomp`
target with `-ffp-contract=off`. A `psprecomp` target the host defines itself gets the flag too,
once the whole project is configured. The reason: BPR's GPU output is checked bit for bit against
psprecomp's software rasterizer, and these compilers fuse a multiply and an add into one
instruction on CPUs that have it (ARM64), which changes the software rasterizer's results. MSVC
does not fuse. A host that builds psprecomp outside CMake must pass the same flag itself.

## Starting the renderer

The host sets the options it wants, then calls `bpr_backend.init`. Do this on the thread that
runs the game, before the game draws anything:

```c
#include "bpr/bpr.h"                    /* includes psprecomp/render.h */

bpr_backend_options(1, 1, 0);           /* scale, MSAA samples, full colour */
bpr_backend_textures(pack_dir, NULL);   /* a PPSSPP-format texture pack, or NULL */
bpr_backend_game("ULUS10432");          /* the disc ID, for a pack's [games] section */
bpr_backend_smooth(0);                  /* frames in between: off */
if (bpr_backend.init(480, 272) == 0)
    psp_render_use(&bpr_backend);       /* from here on the GPU draws */
else
    fprintf(stderr, "no GPU backend, drawing in software\n");
```

Every option call is optional. The ones marked "before init" in [Options](#options) are ignored
once `init` has succeeded. `init` returns 0 on success and -1 on failure; on failure the host does
not call `psp_render_use`, and psprecomp's software rasterizer keeps drawing.

BPR ships its shaders as DXIL (Direct3D 12), SPIR-V (Vulkan) and MSL (Metal). `init` uses the
first of these the GPU device accepts, in that order, and fails when the device accepts none.
SDL picks the driver: Direct3D 12 first on Windows, Vulkan on Linux, Metal on macOS. On Windows,
when no Direct3D 12 device can be made (this can happen when the host already made a Vulkan
device on the same GPU), BPR tries Vulkan. Setting SDL's own `SDL_GPU_DRIVER` variable
(`direct3d12`, `vulkan` or `metal`) forces one driver, with no fallback.

A host that shows a window must call `bpr_window_open` before `bpr_backend.init`. `init` then
draws on the window's GPU device. Opened after `init` has succeeded, the window would need a
device of its own and could not show the backend's pictures, so `bpr_window_open` then fails.
With no window at all, `init` makes its own device and runs headless; tests and recorded runs
work this way.

## The window and the game's thread

The window must live on the process's main thread (macOS requires it), so the game runs on a
thread of its own:

```c
#include "bpr/platform.h"
#include "psprecomp/hle.h"                      /* psp_exit_requested */

static int g_argc;
static char **g_argv;

static void game_thread(void) {
    /* boot psprecomp, start the renderer (above), run the game */
    run_game(g_argc, g_argv);                   /* the host's own function */
}

int main(int argc, char **argv) {
    if (bpr_window_open("My Game", 0) == 0) {   /* 0: pick the size, see below */
        g_argc = argc;
        g_argv = argv;
        start_thread(game_thread);              /* the host's own thread call, 16 MiB stack */
        bpr_window_run(psp_exit_requested);     /* until closed or the game quits */
        return 0;
    }
    return run_game(argc, argv);                /* no window: headless */
}
```

| Call | Thread | What it does |
|---|---|---|
| `bpr_window_open(title, scale)` | Main | Opens a resizable window `scale` times 480 x 272. With `scale` 0, the largest whole multiple that fits in 70% of the primary display's usable height (2 if that height is unknown). Returns 0 on success; -1 if the window or its GPU device could not be made, after undoing everything so the host can fall back to another window, or if `bpr_backend.init` has already succeeded |
| `bpr_window_run(quit)` | Main | Reads input and presents pictures until the window is closed or `quit` (which may be NULL) returns nonzero |
| `bpr_window_closed()` | Any | Nonzero once the window has closed. The game's thread can poll it to stop |
| `bpr_audio_start(rate, block, fill)` | Any | Opens the default audio device for 16-bit stereo at `rate` Hz. SDL's audio thread calls `fill(stereo, frames)` for `block` frames at a time. Returns 0 if the device opened. Returns -1 if it did not, if `rate` or `block` is 0 or less, if `fill` is NULL, or if sound is already playing (call `bpr_audio_stop` first) |
| `bpr_audio_stop()` | Any | Stops the sound `bpr_audio_start` started and closes the device. Once it returns, `fill` is not called again. With nothing playing, it does nothing. Afterwards, `bpr_audio_start` can open the device again. Never call the two at the same time from different threads, and never call either from inside `fill` |

Create the game's thread with a 16 MiB stack. psprecomp gives each guest thread a 16 MiB host
stack, and its boot thread is whichever thread calls `psp_threadman_reset`, which here is the
game's thread.

The window reads the game's front buffer, so neither the window nor the game waits on the other's
presents. When the game presents a frame (`bpr_backend.present`), BPR submits that frame's draws
and then waits for the GPU to finish the frame from two presents earlier. This caps queued GPU work
at two frames, both with a window and headless. Without this wait, a GPU slower than the game (for
example at high scale with MSAA, or in a headless run) would accumulate queued frames and their
upload and uniform buffers until memory ran out; when the GPU keeps up, the game's thread does not
wait. The window presents with vsync when the game shows a new picture, when the window changes,
and at least every 100 ms; with frames in between on, it presents at every display refresh.

Input and window keys (keyboard input is read only while the window has focus; the first gamepad
connected is read even when it does not):

| Keyboard | Gamepad (by position) | PSP |
|---|---|---|
| Arrow keys | D-pad | D-pad |
| (none) | Left stick | Analog stick |
| Z | South (A / Cross) | Cross |
| X | East (B / Circle) | Circle |
| A | West (X / Square) | Square |
| S | North (Y / Triangle) | Triangle |
| Q / W | L1 or L2 / R1 or R2 | L / R |
| Enter | Start | Start |
| Backspace | Back / Select | Select |
| F11 | | Borderless fullscreen on and off |
| Alt+Enter | | Exclusive fullscreen on and off |
| F2 | | Scaling filter: sharp bilinear (the default), nearest, linear |
| F3 | | Look: none (the default), CRT, LCD (see [Post-processing](#post-processing)) |

`BPR_FULLSCREEN=1` opens the window in borderless fullscreen, `BPR_FULLSCREEN=2` in exclusive
fullscreen.

## VRAM the host reads or writes

BPR keeps each target's picture on the GPU and copies it into guest VRAM only when something
reads it. Guest code reads and writes memory through psprecomp's `psp_read` and `psp_write`, which
report VRAM accesses to the backend already. Host code that touches VRAM directly, through a
pointer from `psp_mem_ptr`, must report it with `psp_render_vram_access(addr, size, write)`:

| The host... | Call |
|---|---|
| reads VRAM (a screenshot, a save thumbnail, its own display code) | `psp_render_vram_access(addr, size, 0)` before reading |
| writes VRAM (a decoded movie frame, an overlay, a file read straight into VRAM) | `psp_render_vram_access(addr, size, 1)` before writing |
| decodes a video frame into RAM or VRAM | also `psp_render_video(addr, size)`, so BPR treats textures read from there as video frames for the next 4 frames (no upscaling, and no texture-pack replacement unless the pack sets `video`) |

A read report makes BPR copy the GPU's picture (and depth) into VRAM first. A write report tells
BPR that VRAM there is newer than its picture; BPR takes VRAM's bytes before its next draw.

Report a write before writing, not after. The call itself can write VRAM: it flushes pages BPR
holds on the GPU and overlapping depth buffers into guest VRAM, and copies back a picture when
the write covers part of a pixel or starts or ends part way through a row. Made after the write,
those copies overwrite the new bytes. A host that only learns of a write afterwards (by comparing
VRAM with a copy, for example) can put the old bytes back, report the write, then write the new
bytes again.

A missed report shows as a stale picture: a screenshot of an old frame, a movie frame hidden
under the game's last picture, a texture with old contents. `BPR_CHECK`
([Testing a new game](#testing-a-new-game)) finds them, since it compares the software
rasterizer's VRAM with the GPU's.

`bpr_backend_screenshot(&w, &h)` returns the picture last presented, at the scale it was drawn at
(480 x 272 times the scale), as RGBA8 pixels with alpha opaque. The caller frees it with `free()`.
Call it on the game's thread after a present; it waits for the GPU. It returns NULL when the GPU
did not draw the buffer shown, when there is no GPU, or when the read fails; the host can then read
VRAM instead (after `psp_render_vram_access(addr, size, 0)`). With widescreen on, the picture is
stretched to its aspect, as the window shows it.

## Options

"Before init" calls are ignored once `init` has succeeded. The others can be called from any
thread at any time.

| Call | When | Arguments |
|---|---|---|
| `bpr_backend_options(scale, msaa, full_colour)` | Before init | `scale`: 1 to 8 times the PSP's 480 x 272, or 0 for the smallest multiple that covers the primary display's height (capped at 8). `msaa`: 1, 2, 4 or 8 samples (other values round down to one of these; fewer if the GPU can't do them). `full_colour`: nonzero leaves out the PSP's dithering and 16-bit colour rounding. 1, 1, 0 (the default) draws what the PSP draws. If a game's worth of targets doesn't fit in GPU memory, `init` lowers MSAA, then the scale, and logs it |
| `bpr_backend_anisotropy(samples)` | Any time, from the next draw | Anisotropic filtering: a linearly filtered texture seen at a slant takes up to `samples` (1 to 16) along the pixel's long run of texels, so it stays sharp. The mip level comes from the run's short side, never coarser than the game's own choice. Nearest filtering and video frames are left as they are. 1, the default, draws what the PSP draws |
| `bpr_backend_widescreen(max_aspect)` | Any time, from the next frame | [Widescreen](#widescreen) up to `max_aspect` (width / height, as `21 / 9.0f`; at most 8). 0, or any value not wider than the PSP's, turns it off (the default) |
| `bpr_backend_widescreen_hud(mode)` | Any time | Where widescreen puts 2D: `BPR_HUD_MIDDLE` (the default) or `BPR_HUD_EDGES` |
| `bpr_backend_upscale(factor)` | Any time, from the next textured draw | [Texture upscaling](#texture-upscaling) without a pack: `factor` 2 to 4 (more is taken as 4). 0 or 1, the default, turns it off |
| `bpr_backend_textures(pack, dump)` | Before init | `pack`: a texture-pack folder, or NULL. `dump`: a folder (created if missing) to save each decoded texture into as PNG, under the name a pack would give it, or NULL. Replaces any packs set before |
| `bpr_backend_texture_packs(dirs, n)` | Before init | Several packs at once instead of one: `dirs[0]` is looked in first, and the first pack with a replacement for a texture wins, each pack matching textures by its own `textures.ini`. A missing folder is skipped. Keeps the dump folder. Since `bpr_backend_textures` replaces these packs, call `bpr_backend_textures(NULL, dump)` first to have both |
| `bpr_backend_game(disc_id)` | Before init | The disc ID (`"ULUS10432"`), which picks a pack's per-game file from its `[games]` section |
| `bpr_backend_pipeline_cache(path)` | Before init | A file for the game's list of GPU pipelines (one per draw state: blending, depth, write mask), or NULL. Use one file per game, somewhere writable such as `SDL_GetPrefPath`'s folder. Pipelines made while the game draws are added to the list; at the next `init`, a background thread makes the listed ones, so the first draw that needs one does not stall while it compiles. A damaged file, or one from another BPR version, starts afresh |
| `bpr_backend_smooth(on)` | Before init | [Frames in between](#frames-in-between-and-the-camera-hook) the game's own |
| `bpr_backend_camera(capture, move)` | Before init | The camera hook for frames in between |
| `bpr_backend_room(units_per_metre)` | Any time | [The geometry-aware reverb](#the-geometry-aware-reverb); 0 turns it off |

Call the backend's `shutdown` (`bpr_backend.shutdown()`) on the game's thread after its last
present and before exiting. It stops the pipeline cache's thread, the upscaling workers and the
reverb's thread.

Drawing above 1x: with `scale` above 1, VRAM stays at 1x, lines draw as smooth quads one PSP pixel
wide, and video frames without mip levels use Catmull-Rom bicubic filtering. A 2D draw that maps
the game's own texture one texel to one PSP pixel (`bpr_one_to_one`) uses nearest-neighbour
sampling even when the game requests bilinear filtering, keeping text and menus sharp without
pulling adjacent texels across edges. Stretched or rotated sprites, texture-pack images and those
video frames are not forced to nearest-neighbour. For sprites (the GE's rectangle primitive) and
untransformed (through-mode) triangles with two axis-aligned sides and no texture projection, when
texture alpha is enabled and the draw is not a video, each edge uses an inset cutoff at the nearer
of two positions: the PSP's outermost sample (pixel centre for a sprite, 7/16 into the pixel for a
triangle) or half a texel inside the edge. That half-texel distance uses the coarsest sampled mip
level (including texture-pack mip levels), plus half a target pixel when anisotropic filtering is
active. A pixel closer to the edge than the cutoff also samples at the cutoff and keeps whichever
of the two samples has lower alpha. Sprites cut from a texture sheet then pull no more of
neighbouring texels across a transparent border than at 1x, while opaque tiles and strips still
meet as before. Scale 1, 3D triangles, slanted or texture-projected 2D triangles, draws without
texture alpha and videos are unchanged.

Texture packs: a pack folder holds `textures.ini`, or hash-named images alone, or `textures.zip`
(which must contain `textures.ini` and is used instead of the folder's files). Images may be PNG,
DDS (BC1, BC2, BC3, BC7), KTX2 (Basis ETC1S or UASTC) or ZIM. Textures are matched by PPSSPP's
rules, so a pack made for PPSSPP works unchanged. A host can look for one where PPSSPP keeps them
(`memstick/PSP/TEXTURES/<disc ID>`) and let the player choose another folder. Pack images are kept
in GPU memory within `BPR_PACK_MB` (512 MB by default). Pack images replace textures only on the
GPU; the software rasterizer and `BPR_CHECK` use the game's original textures.

A pack is read as untrusted input, so a small compressed file can't claim gigabytes of memory:

- A pack file is at most 258 MB (256 MB, the largest decoded image, plus 2 MB). A larger file is
  not read.
- An image's header may give at most 8192 x 8192 pixels in all. A PNG's compressed data may not
  inflate to more than the rows its header names.
- A decoded image, all its mip levels together, may be no larger than `BPR_PACK_MB`, and never
  larger than 1 GB, whatever `BPR_PACK_MB` is.
- `[hashranges]`, `[reducehashranges]` and `[filtering]` take at most 65536 entries each.
- File names in `textures.ini` and its `[games]` file must stay inside the pack: no `..`, no drive
  letter, no absolute path.
- A `textures.zip` that exists but can't be read refuses the whole pack. BPR does not fall back to
  the folder's loose files.

Each refused image is logged.

## Widescreen

The PSP's 480 x 272 is already about 16:9, so widescreen is for wider displays (21:9, 32:9).
`bpr_backend_widescreen(max_aspect)` turns it on. A host with no setting of its own gets it from
`BPR_WIDE=<aspect>`, which `init` reads when the host has not turned widescreen on:

```c
bpr_backend_widescreen(21 / 9.0f);           /* up to 21:9; 0 turns it off */
```

**Aspect.** BPR draws at the window's aspect, up to `max_aspect`, when the window is at least 3%
wider than the PSP's aspect; otherwise at the PSP's. Headless, it draws at `max_aspect`. The
window reports its aspect as it opens, so the first frames are drawn at it, not at `max_aspect`.
The window shows each picture at the aspect it was drawn at, so a frame is never shown at another
frame's aspect.

**How it works.** VRAM, targets, copy-backs and textures keep the PSP's 480 x 272. BPR squeezes
what the game draws toward the screen's middle, and the window stretches the picture back out:

- 3D in perspective, drawn into a full-width buffer the game showed in its last eight presents
  and with a scissor covering the whole width, is squeezed through its transform (the x scale and
  the viewport's centre are multiplied by the PSP's aspect over the drawn one). What lay past the
  PSP's left and right edges comes into the 480 columns. This marks the buffer *wide*.
- While a buffer is wide, 2D (and 3D with an orthographic projection) is squeezed about the
  middle too, so a HUD keeps the PSP's aspect, in the middle of the screen.
- Left as they are: clears, anything covering the whole width (a fade, an overlay), 2D textured
  from a buffer the GPU drew (a copy of the frame), and anything drawn before the buffer is wide.
- A colour clear, an opaque 2D picture over the whole screen, or the CPU writing the whole buffer
  (a movie) resets the buffer to the PSP's aspect. It is shown at that aspect until 3D in
  perspective is drawn into it again.

Cases that keep an aspect instead of resetting:

- An opaque copy over the whole screen of a frame shown in the last eight presents takes that
  frame's aspect.
- A whole buffer the CPU writes, after reading about as much of a picture drawn wide that frame
  (a CPU copy of the frame), keeps that picture's aspect.
- A buffer made taller (its textures grown) keeps its own picture's aspect.

A texture read from bytes the CPU has rewritten since the GPU drew there is not taken for a copy
of a frame.

**HUD placement.** `bpr_backend_widescreen_hud(mode)` sets where 2D goes. A host with no setting
of its own gets it from `BPR_WIDE_HUD=edges`, which `init` reads while the mode is still the
default:

```c
bpr_backend_widescreen_hud(BPR_HUD_EDGES);   /* HUD pieces at the sides stay at the sides */
```

- `BPR_HUD_MIDDLE`, the default: all 2D is squeezed about the screen's middle, as above.
- `BPR_HUD_EDGES`: a 2D draw wholly in the left 40% of the screen (x up to 192) is squeezed about
  the left edge, one wholly in the right 40% (x from 288) about the right edge, and the rest about
  the middle. A HUD anchored to the PSP's edges then stays at the wider screen's edges. It is not
  the default because 2D drawn over the 3D (particles drawn as sprites) moves with it, away from
  the 3D under it, and a line of text drawn one letter at a time across the 40% mark comes apart.

**Limits.** Widescreen is off whenever the software rasterizer draws (`BPR_CHECK`,
`BPR_SOFTWARE`), since VRAM is then the software's; output is then unchanged. Otherwise:

- A game culls what lies outside its own view, so objects at the sides can be missing or pop in.
- A game that draws its scene off screen and copies it to the shown buffer gets no widescreen.
- HUD elements anchored to the PSP's edges end up toward the middle unless the host picks
  `BPR_HUD_EDGES` for that game, which has limits of its own (above).
- A buffer the game has not shown yet (the first frames, a new buffer) is drawn at the PSP's
  aspect for its first frame.
- A copy of a squeezed frame that is blended, or covers less than the whole screen, drawn after a
  clear, is shown at the PSP's aspect.
- Squeezed 2D that maps one texel to one PSP pixel takes the nearest texel at a scale above 1, as
  it does unsqueezed. Where the squeeze times the scale is under 1 (at 2x, aspects past about
  3.5, such as 32:9), it drops texel columns.

## Post-processing

`bpr_window_post(fxaa, sharpen, look)` adds the window's last passes over the picture. It can be
called from any thread at any time and takes effect at the window's next present:

```c
#include "bpr/platform.h"

bpr_window_post(1, 0.5f, BPR_LOOK_CRT);      /* FXAA, half sharpening, the CRT look */
bpr_window_post(0, 0.0f, BPR_LOOK_NONE);     /* all off, the default */
```

| Argument | Effect |
|---|---|
| `fxaa` | Nonzero: FXAA over the picture at the scale it was drawn at, before it is scaled to the window. Skipped while the backend draws with MSAA |
| `sharpen` | Contrast-adaptive sharpening as the picture is scaled, from 0 (off) to 1 (strongest); values outside are clamped |
| `look` | `BPR_LOOK_NONE`; `BPR_LOOK_CRT` (scanlines for each PSP line, wider where brighter, and an aperture grille of red, green and blue columns); or `BPR_LOOK_LCD` (a darker grid between PSP pixels, each pixel's thirds tinted red, green and blue). Any other value means none |

A look takes one colour per PSP line (CRT) or per PSP pixel (LCD) at the PSP's size; a picture
drawn at a higher scale keeps the detail the scale adds, under the lines or the grid. Under
widescreen the LCD's cells stay square: 272 rows, and as many columns as square cells fit (480 at
the PSP's aspect, more when the picture is stretched wider). A look fades in with the window's
size: none at 2 window pixels per PSP line or fewer, full at 4 or more.

F3 in the window steps the look (none, CRT, LCD) on from the one in effect, including one a host's
`bpr_window_post` set at the same moment, and leaves FXAA and sharpening as they are. The host's
next `bpr_window_post` call replaces it.

A host with no setting of its own gets the passes from `BPR_POST`: a list of `fxaa`, `sharpen`
(0.5) or `sharpen=<0..1>`, `crt` and `lcd`, separated by commas or spaces, as
`BPR_POST=fxaa,sharpen=0.3,lcd`. Words are matched without regard to case, unknown words are
ignored, and of `crt` and `lcd` the last one wins. It is read when the window opens and by
`bpr_window_screenshot`, and only while the host has not called `bpr_window_post`.

All passes are off by default, and with all of them off the window draws the plain scaled
picture. They change only what the window shows: VRAM, the backend's picture and
`bpr_backend_screenshot` stay as drawn.

`bpr_window_screenshot(w, h)` returns the picture as a w x h window would show it (each side 1 to
16384): the black bars, the scaling filter (the one F2 last picked; sharp bilinear by default) and
the passes, as w x h RGBA8 pixels with alpha opaque. The caller frees it with `free()`. It draws
through the same code as the window, at the aspect the picture was drawn at. Call it on the game's
thread after a present; it waits for the GPU. It also works without a window, and returns NULL
when the GPU did not draw the buffer shown. Its limits:

- It shows the frame the game presented, not the frames in between the window may be showing.
- If the passes can't be made (their shaders or pipelines fail), the window and the screenshot
  fall back to the plain scale for the rest of the run, and BPR logs it once.
- There is no SMAA. FXAA is the only anti-aliasing pass, and it is off under MSAA.

`bpr_demo --post LIST` (the same words as `BPR_POST`) turns the passes on and saves each frame as
`wNNNN.ppm` through `bpr_window_screenshot`, at `--shot WxH` (1920 x 1080 if `--shot` is not
given).

## Texture upscaling

`bpr_backend_upscale(factor)` draws the game's textures, every mip level, `factor` times larger
in each direction, without a texture pack. It can be called from any thread at any time. A host
with no setting of its own gets it from `BPR_UPSCALE=<factor>`, which `init` reads when the host
has not turned upscaling on:

```c
bpr_backend_upscale(3);                      /* 3 times larger; 0 or 1 turns it off */
```

`factor` is 2 to 4 (more is taken as 4); 0 or 1, the default, leaves textures at the game's size.
A change takes effect at the next textured draw and decodes every texture again (a pack's images
stay loaded). Upscaling is off whenever the software rasterizer draws (`BPR_CHECK`,
`BPR_SOFTWARE`), since VRAM is then the software's.

The filter (`src/upscale.c`) is edge-directed, in the manner of xBR, and written for BPR; xBRZ's
own code is GPL and is not used. Each texel becomes `factor` x `factor` pixels:

- Where the colours around a texel's corner show an edge running diagonally past it, that corner
  is blended along the diagonal, so a staircase becomes a smooth slope.
- Inside a texel, colours blend toward neighbours that look alike, so a gradient stays smooth
  instead of turning into blocks, and not toward ones that don't, so straight edges and text stay
  as sharp as the game drew them.
- Where alpha varies across a texture, it counts as coverage: transparent texels add no colour,
  whatever their RGB. A texture with one alpha throughout (all opaque, or all 0 where a game draws
  the RGB alone) has its RGB filtered as it is, so transparent texels keep their colour.
- Past a texture's edges, the filter wraps around or repeats the edge texel, matching how the
  texture is drawn.

**Timing.** Worker threads run the filter: a quarter of the CPU cores, 1 to 4 threads, started at
the first texture to filter. The game's thread never waits for them:

- A newly decoded texture is drawn at the game's size, and a copy of its texels goes to a worker.
  The filtered levels replace it at the next present (or, for a host that draws several frames
  per present, at a texture lookup 100 ms after the last present), as long as the texture still
  holds the texels they were filtered from. A new texture is therefore drawn at the game's size
  for a frame or a few.
- At most 256 textures, holding at most 256 MiB of texels, wait for a worker. Past that, a texture
  is drawn at the game's size and sent once it has stayed unchanged for 30 frames.
- A texture rewritten within 60 frames of its last decode (an animated one) is drawn at the game's
  size until it stays unchanged for 30 frames, since filtering it every frame would cost too much.
- If no worker thread can be made, upscaling stays off for the rest of the run, and BPR logs it.

Measured cost, at commit e0e0a88: Kingdom Hearts Birth by Sleep at 3x scale, with
`BPR_UPSCALE=3` and widescreen, ran 4,206 game frames in 110 s, against 4,251 without either.

Left at the game's size:

- a texture pack's images (a pack's replacement wins);
- video frames (`psp_render_video`);
- textures built on the GPU from pictures it drew, and textures over a buffer it draws into;
- textures drawn with a colour test, whose exact colours the filter's in-between colours would
  miss (once drawn with one, a texture goes back to the game's texels from its next draw);
- a texture whose levels, upscaled, would pass 16 MiB;
- any texture that would take the texture cache past 1 GiB.

Other limits:

- In a tightly packed atlas, a tile's edges can take a little of the next tile.
- While upscaling, the wrap or clamp mode is part of a texture's cache key, so a texture drawn both
  ways is decoded and filtered twice.
- `bpr_backend_textures`' dump folder gets the game's texels, not the upscaled ones.

`bpr_demo --upscale N` draws the demo with it.

## Frames in between and the camera hook

`bpr_backend_smooth(1)` (before init) gives a display faster than the game's frame rate a new
picture at every refresh. Each time the game presents a target into which new primitives were
drawn, BPR records that frame (keeping the last two), and the window redraws the newest kept frame
at every display refresh:

- **Interpolation (the default, when no camera hook is moving the camera):** BPR draws paired
  primitives between their places in the last two kept frames, so the picture runs one game frame
  late. Unpaired primitives are drawn as in the newer frame.
- **Camera hook (`bpr_backend_camera`):** while the hook reports that the camera is moving by a
  rule the host knows, BPR redraws the 3D world from the camera's position at that refresh, with
  no one-frame delay. 2D primitives stay as drawn. When a camera move ends, BPR holds the newest
  frame as drawn instead of interpolating backward to the older frame; on later still frames it
  falls back to interpolation.

**Pairing and moving primitives.** In interpolation mode, BPR pairs each primitive in the newer
kept frame with one in the older frame by a key (3D and 2D keys never match each other). All 2D
distance thresholds below are in PSP pixels (480 x 272 screen coordinates):

- **3D primitives** (transformed draws): BPR pairs them by vertex buffer address in guest memory,
  primitive type and vertex count, then draw order. For each pair, BPR compares the older and newer
  `world` and `view` matrices. If either changes by 2000 units or more on any translation axis, or
  by 0.75 or more in any element of its 3x3 rotation/scale part, BPR treats it as a cut and draws
  the primitive with the newer frame's matrices. Otherwise, BPR blends `world` and `view` (rotation
  by shortest-arc quaternion spherical linear interpolation, per-axis scale and translation
  linearly; mirrors and shears element by element), blends the 4x4 projection matrix linearly
  element by element, and retransforms the vertices (recomputing fog if enabled).
- **2D primitives** (GE through-mode draws, whose vertices are already in screen coordinates
  without a 3D transform): BPR pairs them by their picture, ignoring screen position. The key
  covers primitive type, vertex count, texture address (0 when untextured or a clear), and every
  vertex's texture coordinates and colour. When one picture appears more than once in either frame
  (such as tiles or repeated letters), BPR pairs the copies in draw order, or applies a small index
  shift around the difference in copy counts when that lowers the median distance their first
  vertices moved (for example, when copies scroll on or off at the front of the list; ties keep the
  smaller shift). If such a copy's first vertex moved more than 2 pixels in x or y, it keeps its
  pair only when the primitive drawn immediately before or immediately after it in the newer frame
  is also a paired 2D primitive whose first vertex moved by the exact same (x, y) offset; otherwise
  BPR unpairs it. This stops rewritten text (such as a menu's help line) from sliding repeated
  letters across the line, while keeping wobbling tiles (up to 2 pixels) and rows or panels moving
  together paired. A picture drawn once in each frame keeps its pair regardless of its neighbours.
- **2D movement checks:** after pairing, BPR unpairs any 2D primitive whose first vertex moved more
  than 8 pixels in x or y from rest and draws it as in the newer frame. A primitive counts as at
  rest when its pair in the older frame had not moved since the kept frame before that, or was new
  there (with no pair in it). Menu cursors and highlights jumping a row
  therefore snap instead of appearing halfway between rows, while primitives already in motion
  (such as a sliding panel or scrolling row) and moves of up to 8 pixels from rest still
  interpolate. At redraw time, a primitive that kept its pair interpolates linearly in x and y only
  when both frames use the same GPU texture buffer (texels were not overwritten at that address),
  have matching vertex count, texture coordinates and colour on every vertex, and have no vertex
  that moved more than 64 pixels in x or y. BPR draws any unpaired primitive, texture update,
  animation frame change, fade, scroll by texture coordinates or jump past 64 pixels as in the
  newer frame.

**Scissor box for moved draws.** A scissor box is the clipping rectangle that limits which pixels
a draw can write to. During normal drawing, BPR shrinks each plain draw's GPU scissor box on the
right and bottom to where its vertices end in the game's frame. In both camera-hook and
interpolation modes, BPR recomputes the scissor box of every plain draw (a draw that does not wrap
past the target's stride) from its moved vertex positions, bounded by the game's scissor rectangle
(from 0), the target's stride and the target's row count. VRAM snapshots and 2D draws that wrapped
past the stride keep their recorded scissor box.

**The camera hook.**

```c
/* Called on the game's thread as each frame is shown. Returns nonzero if the camera is
 * moving by a rule the host knows, and saves what `move` needs in `state`
 * (BPR_CAMERA_STATE bytes, 256). */
static int capture(void *state);

/* Called on the window's thread, t game frames after that frame was shown (0 to 1 and
 * beyond). The hook writes both `from` (the 4x3 VIEW matrix the game drew its 3D world
 * with) and `to` (the 4x3 VIEW matrix for time t), in the GE's order. Returns nonzero to
 * apply the move, or 0 to draw the frame as it is. */
static int move(const void *state, float t, float from[12], float to[12]);

bpr_backend_smooth(1);
bpr_backend_camera(capture, move);
```

BPR matches 3D primitives whose recorded VIEW matrix is within 1.0 in translation and 0.001 in
every 3x3 element of `from`, moves them to `to` (recomputing fog if enabled), and leaves other 3D
primitives and all 2D primitives as drawn. If `move` returns 0 or `from` has no inverse, the frame
is drawn as it is. Persona's recomp has a hook for its first-person dungeon
([`src/camera_persona.c`](https://github.com/vVKamiVv/persona-psp-recomp/blob/main/src/camera_persona.c)),
which reads the game's own walk and turn state.

`BPR_REDRAW_CHECK=1` turns frames in between on and checks them: each shown frame drawn again must
match the game's own, and a frame the hook moved on by one game frame is compared with the game's
next frame. Results are printed as `bpr redraw:` lines. With `BPR_REDRAW_CHECK=1`,
`BPR_REDRAW_DIR=<folder>` (the folder must exist; starts at `BPR_CHECK_FROM`, default 0) saves up
to 40 pairs: the game's frame (`fNNNNNN_game.ppm`) and a half-frame redraw (`fNNNNNN_half.ppm`,
halfway from the previous kept frame in interpolation mode, or `fNNNNNN_half_cam.ppm`, halfway
toward the next frame while the camera hook moved the camera).

## The geometry-aware reverb

`bpr_backend_room(units_per_metre)` turns on a reverb that follows the room the camera is in.
`units_per_metre` is the game's units in a metre (1 if the game works in metres; a guess within a
factor of two still gives a plausible room). It can be called before or after init, from any
thread; 0 turns it off.

While it is on, the backend keeps the opaque 3D triangles it draws (transformed, depth-tested and
depth-writing) across frames. Every fourth shown frame it casts 128 rays from the camera through
them to estimate the room around it. Sound goes through it with `bpr_reverb`:

```c
bpr_backend_room(1.0f);                       /* the game's units are metres */
...
/* send: what the game sends to reverb; mix: the output it is added to */
bpr_reverb(send, mix, frames, 44100);
```

| Call | What it does |
|---|---|
| `bpr_reverb(send, mix, frames, rate)` | Runs `frames` of 16-bit stereo (`send`, left and right interleaved) through the reverb for the current room and adds the result into `mix` (same layout, clipped to 16 bits; `send` and `mix` may be the same buffer). `rate` in Hz; delays are kept in full up to 48 kHz, and a new rate restarts the reverb. With no decay, or a fully open room, it adds nothing. There is one reverb: call it from one thread at a time |
| `bpr_backend_room_now()` | The current estimate, from any thread: `size` (mean distance to what the rays met, in metres), `open` (share of rays that met nothing within 100 m, 0 to 1) and `decay` (seconds to -60 dB). `{ 0, 1, 0 }` (open, no reverb) before the first estimate and while off |

`send` is what should sound in the room. On the PSP that is the voices a game gives a reverb send
(the send levels of sceSasCore's `SetVolume`), not music streamed outside SAS. psprecomp mixes
those sends and passes them to a hook every SAS frame, on the thread that calls `__sceSasCore`,
then scales what the hook adds by the effect volume the game sets. While the game has its reverb
off, `send` is silence and the hook's output is not heard. With no hook, psprecomp runs its own
reverb, the PSP's nine types. Until the game calls `RevVON`, its switch for the reverb, a hook
counts as switched on and psprecomp's own reverb as off. A recomp built on psprecomp puts BPR's
reverb in place of psprecomp's with one line, before the game starts:

```c
psp_sas_set_effect(bpr_reverb);               /* psprecomp's SAS reverb sends, into the room */
```

`psp_sas_set_effect` is declared in `psprecomp/hle.h` on the `persona` branch of
[vVKamiVv/psprecomp](https://github.com/vVKamiVv/psprecomp/tree/persona) from commit 2d64ac5 on.
A host that attaches the reverb builds against that commit or later. psprecomp's own reverb came
with commit 6d4e8a1; before it, a game without a hook had no reverb.

The reverb's level against the direct sound follows the room constant (Sabine's reverberant
field, from the surface around the listener at the room's size and its absorption, with open
directions absorbing everything): a small closed room sounds loud, a big hall quieter, open ground
nearly dry. Measured at commit e0e0a88 in Monster Hunter Freedom Unite, the village's reverb
sits about 20 dB under the house's.

**What it cannot know** is what the game never draws:

- A room counts once its walls have been drawn.
- A ray that meets nothing counts as open in directions the game has shown since the last new
  place. In directions never in view, it counts by how much sky is open overhead: rays within 45
  degrees of straight up that meet a downward-facing surface count as a roof. So under a roof, the
  walls behind a camera that never turns count as walls not yet drawn; under open sky they count
  as open.
- Every surface absorbs the same.
- "Up" is the direction the world matrix gives a model's +y. In a game whose models point up along
  another axis, walls facing +y are left out as floor (the room reads a little more open), and the
  real floor counts as walls.

`BPR_ROOM_LOG=1` logs, about once a second and at each new place, how the room was
measured (`rays`, or `view` while the store of triangles fills), the triangles drawn and kept, the
estimate, and its cost: `(X ms on the drawing path, Y on the room's thread)`.

The rays are cast on a thread of their own, named "bpr room", started at the first estimate. The
drawing path only copies the frame's triangles and hands them over, and waits only if the last
estimate is still running. The room therefore reaches the reverb one estimate (four shown frames)
after the frame it was measured in. The backend's `shutdown` stops the thread. If the thread
can't be made, the estimate runs on the drawing path (logged once), and the log's last field
reads `Y more on it`.

## Testing a new game

`BPR_CHECK=1` has psprecomp's software rasterizer draw every primitive into VRAM as well, and
compares the GPU's picture with it after every frame. It prints a line every 120 frames, and for
any frame whose mean difference is above 4:

```
bpr check: frame 12359 mad 0.000 (0.00% of pixels off by >8); 12360 frames mean 0.000, worst 0.000 at 0
```

`mad` is the mean absolute difference per colour channel (0 to 255) over the area the frame
covered in the target. The percentage counts pixels where any channel differs by more than 8.
At scale 1 without MSAA it should be 0.000. Above scale 1, each scale x scale block's mean is
compared with the software pixel, so edges differ, and a blend can be a rounding step off,
because the GPU's blending rounds it there. Both also differ with MSAA.

To bring up a new game:

1. Run it, headless or in the window, with `BPR_CHECK=1 BPR_CHECK_DIR=<folder>` (the folder must
   exist). The first 20 frames whose mean difference is above `BPR_CHECK_MIN` (default 1),
   counting from frame `BPR_CHECK_FROM` (default 0), are saved there as `fNNNNNN_gpu.ppm` and
   `fNNNNNN_sw.ppm` pairs, plus `fNNNNNN_gpu_<scale>x.ppm` (the GPU's picture at full size) when
   the scale is above 1.
2. Read the report at exit ([Reading the report](#reading-the-report)). Copy-backs with pixels
   unlike the software's, primitives drawn in software, and primitives drawn without their texture
   point at what differs.
3. Drive the game into its heavy scenes (battles, effects, menus over 3D) with an input script or
   saves, since title screens use little of the GE.
4. Run again without `BPR_CHECK` to measure speed. The check draws everything twice and copies
   pictures back to compare them, so its timings say nothing about the GPU path's.
5. Try each driver the platform has (`SDL_GPU_DRIVER=direct3d12`, `vulkan` or `metal`) and, on a
   machine with two GPUs, `BPR_LOW_POWER=1` to test on the other one.

A difference found this way is a gap in BPR, not in the game. Report it so it is fixed in BPR for
every game, as an issue on
[BPR's tracker](https://github.com/vVKamiVv/BaiserPortableRenderer/issues); do not work around it
in the host.

## Reading the report

`bpr_backend_report()` prints one line to stderr; call it at exit. It prints nothing if `init`
never succeeded. Its parts:

| Part | Meaning |
|---|---|
| targets, pipelines | Targets drawn into and GPU pipelines made: the time spent making pipelines while the game drew (in all, and the slowest one), and how many of the pipeline cache's list were made at start, and in what time |
| not drawn: N textures | Textured primitives whose texture couldn't be made, drawn without it |
| N primitives drawn in software | Primitives the GPU path leaves to the software rasterizer, one at a time: those with mip levels larger than 1024 texels, and those that run past the target's stride (into the next rows) and either are as wide as the stride, have a vertex behind the eye, or use a depth buffer of another stride |
| runs read their target | Draws the GPU's fixed-function stages can't do exactly (some stencil tests, logic ops, some blend factors, write masks over part of a channel), drawn in runs that read the target in the shader |
| pictures copied back to VRAM | Copy-backs, each a wait on the GPU. Under `BPR_CHECK`, "pixels unlike the software's" should be 0 |
| depth buffers copied back | The same for depth |
| syncs for a target drawn over another's bytes | A target drawn over another target's bytes (another stride or format over the same VRAM): its picture went to VRAM, and the other target took those rows back before its next draw |
| textures, new layouts and depth buffers taken from the GPU instead | Reads the GPU served from its own copy of VRAM, with no wait |
| VRAM pages read back after | Pages of that GPU copy read back later because the CPU side reached them |
| pack images let go for the budget | Texture-pack images released to stay within `BPR_PACK_MB` |
| s waiting on read-backs | Time spent waiting on GPU read-backs (VRAM and depth copy-backs, checks and screenshots), depth's share, and the worst single frame's; excludes the two-frame GPU wait at present |

With frames in between on, a second line counts the frames kept, how many of them repaint only
part of the picture, how many redraws started from the picture before, and the GPU buffers
renewed.

## Environment variables

These are read by BPR at run time. Where a variable sets an option the API also sets, the host's
call wins; the variable applies only to a host with no setting of its own.

| Variable | Effect |
|---|---|
| `BPR_CHECK=1` | Draws every primitive in the software rasterizer too, compares every frame and every copy-back with it, and logs the difference. Unset, empty or `0`: off |
| `BPR_CHECK_DIR=<folder>` | With `BPR_CHECK=1`, saves the first 20 frames that differ as PPM pairs (plus `fNNNNNN_gpu_<scale>x.ppm` when the scale is above 1). The folder must exist |
| `BPR_CHECK_MIN=<n>` | A frame is saved when its mean difference is above this (default 1) |
| `BPR_CHECK_FROM=<frame>` | The first frame to save (default 0). Also applies to `BPR_REDRAW_DIR` |
| `BPR_SOFTWARE=1` | Draws every primitive in the software rasterizer too, so VRAM stays exact, without the comparison |
| `BPR_REDRAW_CHECK=1` | Turns on frames in between and checks them. Unset, empty or `0`: off |
| `BPR_REDRAW_DIR=<folder>` | With `BPR_REDRAW_CHECK=1`, saves up to 40 frame pairs as PPM. The folder must exist |
| `BPR_LOW_POWER=1` | Asks SDL for the low-power GPU where there are two, to test on the other GPU |
| `BPR_GPU_DEBUG=1` | Turns on SDL's GPU validation (on macOS, Apple's Metal validation layer). Off by default |
| `BPR_WIDE=<aspect>` | Widescreen up to that aspect (`2.33` for 21:9, `3.56` for 32:9). Read at init, only when the host has not turned widescreen on |
| `BPR_WIDE_HUD=edges` | With widescreen, keeps 2D wholly in the left or right 40% of the screen at that edge (`BPR_HUD_EDGES`). Read at init, only while the mode is still the default (`middle`) |
| `BPR_UPSCALE=<factor>` | Texture upscaling at that factor (2 to 4). Read at init, only when the host has not turned upscaling on |
| `BPR_POST=<list>` | The window's post-processing: `fxaa`, `sharpen` or `sharpen=<0..1>`, `crt`, `lcd`, separated by commas or spaces. Read when the window opens, only when the host has not called `bpr_window_post` |
| `BPR_FULLSCREEN=1` | Opens the window in borderless fullscreen; `2` in exclusive fullscreen |
| `BPR_PACK_MB=<n>` | The GPU memory budget for texture-pack images, in MB (default 512; 0 for no limit). Over it, the images drawn longest ago are released and loaded again when next drawn |
| `BPR_ROOM_LOG` | `1`: with the reverb on, logs how the room was measured, about once a second and at each new place |
| `BPR_PACING=1` | When the window closes, prints the times between presents and the number of vblanks that passed with no new picture |
| `SDL_GPU_DRIVER` | SDL's own: `direct3d12`, `vulkan` or `metal`. Forces that driver, with no fallback |
