# Using BaiserPortableRenderer in a recomp

How a PSP recomp built on psprecomp (the *host*) draws with BaiserPortableRenderer (BPR): linking
it, starting it, running its window, telling it about VRAM the host touches itself, its options,
and testing a new game with it. The API is in `include/bpr/bpr.h` (the GPU backend) and
`include/bpr/platform.h` (the window, input and audio); psprecomp's side is
`psprecomp/render.h`.

- [Linking](#linking)
- [Starting the renderer](#starting-the-renderer)
- [The window and the game's thread](#the-window-and-the-games-thread)
- [VRAM the host reads or writes](#vram-the-host-reads-or-writes)
- [Options](#options)
- [Widescreen](#widescreen)
- [Post-processing](#post-processing)
- [Texture upscaling](#texture-upscaling)
- [Frames in between and the camera hook](#frames-in-between-and-the-camera-hook)
- [Testing a new game](#testing-a-new-game)
- [Reading the report](#reading-the-report)
- [Environment variables](#environment-variables)

## Linking

BPR is a CMake project. A host adds it as a subdirectory, points it at the host's own psprecomp
checkout, and links `baiser`:

```cmake
set(BPR_PSPRECOMP_DIR ${CMAKE_SOURCE_DIR}/external/psprecomp CACHE PATH "" FORCE)
set(BPR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(path/to/BaiserPortableRenderer baiser)
target_link_libraries(my_game PRIVATE baiser)
```

| Target | What it is |
|---|---|
| `baiser` | The GPU backend and the SDL3 window, input, audio and presenter. Links SDL3 statically |
| `baiser_prims` | GE primitives to GPU triangles, texture-pack lookups, the texture upscaling filter and the frames-in-between maths, with no GPU code. `-DBPR_SDL3=OFF` builds this alone |

`BPR_PSPRECOMP_DIR` must hold `include/psprecomp/render.h`; it defaults to the submodule in
`external/psprecomp`. Point it at the psprecomp the host builds with, so both sides agree on the
backend interface. `baiser` calls psprecomp's software rasterizer, texture decoder,
`psp_display_read` and `psp_ctrl_set`, so the host links psprecomp too, as it already does.

Building needs a C11 compiler and a C++17 compiler (for Basis Universal and `src/ktx2.cpp`). The
first configure fetches SDL3, miniz, bcdec and Basis Universal at pinned versions, so it needs
internet. Nothing else is needed at run time: the shaders are built into the library.

On GCC and Clang (`clang-cl` too), CMake builds BPR's targets and `psprecomp` with
`-ffp-contract=off` (a host's own `psprecomp` target gets the same once the whole project is
configured), because the GPU matches the software rasterizer to the bit and fused multiply-adds
(as on ARM64) shift the software's results. A host that builds `psprecomp` outside CMake needs
the same flag.

## Starting the renderer

Everything except `init` is optional and goes before it. Call them on the thread that runs the
game, before the game draws anything:

```c
#include "bpr/bpr.h"

bpr_backend_options(1, 1, 0);           /* scale, MSAA samples, full colour */
bpr_backend_textures(pack_dir, NULL);   /* a PPSSPP-format texture pack, or NULL */
bpr_backend_game("ULUS10432");          /* the disc ID, for a pack's [games] section */
bpr_backend_smooth(0);                  /* frames in between: off */
if (bpr_backend.init(480, 272) == 0)
    psp_render_use(&bpr_backend);       /* from here on the GPU draws */
else
    fprintf(stderr, "no GPU backend, drawing in software\n");
```

BPR ships DXIL, SPIR-V and MSL shaders, so the GPU backend draws on Direct3D 12, Vulkan and
Metal. `init` uses the first of DXIL, SPIR-V and MSL the device takes, and fails (leaving
psprecomp's software rasterizer in place) when no GPU takes any of them. On Windows it tries
Direct3D 12 first and Vulkan when a Direct3D 12 device can't be made (as can happen beside a Vulkan
device the host made on the same GPU); on Linux it uses Vulkan; on macOS it uses Metal. SDL's own
`SDL_GPU_DRIVER` (`direct3d12`, `vulkan` or `metal`) picks one, with no fallback.

A host with a window calls `bpr_window_open` before `bpr_backend.init`, so `init` draws on the
window's GPU device; otherwise `init` makes a GPU device of its own whose pictures the window
cannot show. With no window at all, `init` makes its own device and runs headless, which is how
tests and recorded runs work: frames are drawn and checked, nothing is shown.

## The window and the game's thread

The window has to live on the process's main thread (macOS requires it), so the game runs on a
thread of its own:

```c
#include "bpr/platform.h"

static int g_argc;
static char **g_argv;

static void game_thread(void) {
    /* boot psprecomp, set the renderer up (above), run the game */
    run_game(g_argc, g_argv);
}

int main(int argc, char **argv) {
    if (bpr_window_open("My Game", 0) == 0) {   /* 0: the largest whole multiple that fits */
        g_argc = argc;
        g_argv = argv;
        start_thread(game_thread);              /* the host's own thread call */
        bpr_window_run(psp_exit_requested);     /* until closed or the game quits */
        return 0;
    }
    return run_game(argc, argv);                /* no window: headless */
}
```

`bpr_window_open(title, scale)` opens the window at `scale` times 480 x 272. `bpr_window_run(quit)`
handles input and presents until the window is closed or `quit` returns nonzero;
`bpr_window_closed()` can be asked from any thread. psprecomp gives guest threads 16 MB of stack,
and the game's thread needs as much, since psprecomp's boot thread is whichever thread sets it up.

The window reads the game's front buffer, so neither side waits on the other. It also turns the
keyboard and gamepads into sceCtrl input; the full key table is at the top of `platform.h`.

Audio is separate: `bpr_audio_start(rate, block, fill)` opens the default device for 16-bit
stereo at `rate` Hz, and SDL's audio thread calls `fill(stereo, frames)` for `block` frames at a
time.

## VRAM the host reads or writes

BPR keeps each framebuffer's picture on the GPU and puts it in guest VRAM only when something
reads it. Guest code's reads and writes go through psprecomp's `psp_read` and `psp_write`, which
tell the backend already. Host code that touches VRAM directly, through `psp_mem_ptr`, has to say
so with `psp_render_vram_access(addr, size, write)`:

| The host... | Call |
|---|---|
| reads VRAM (a screenshot, a save thumbnail, its own display code) | `psp_render_vram_access(addr, size, 0)` before reading |
| writes VRAM (a decoded movie frame, an overlay, a file read straight into VRAM) | `psp_render_vram_access(addr, size, 1)` before writing |
| decodes a video frame into RAM or VRAM | also `psp_render_video(addr, size)`, so textures read from there are treated as a video's |

A read gets the GPU's picture (and depth) into VRAM first. A write tells BPR that VRAM there is
newer than its picture, which then takes VRAM's bytes before its next draw. Always report a write
before writing: the call flushes any newer GPU-side VRAM pages and overlapping depth buffers into
guest VRAM (and copies back a picture for a write that covers part of a pixel or rows begun or
ended part way), which would otherwise overwrite the new bytes. A host that only learns of a write
afterwards (by comparing VRAM with a copy, say) can put the old bytes back, report the write, then
write the new bytes.

A screenshot at the scale it was drawn at, rather than VRAM's 480 x 272, comes from
`bpr_backend_screenshot(&w, &h)`: the picture last presented as the GPU drew it, RGBA8, which
the caller frees. Call it on the game's thread after a present; it waits for the GPU. It returns
NULL when the GPU did not draw the buffer shown, with no GPU, or when the read fails; the host can
then read VRAM instead (after `psp_render_vram_access`). With widescreen it is stretched to the
picture's aspect, as the window shows it.

A missed report shows as a stale picture: a screenshot of an old frame, a movie frame under the
game's last picture, a texture with old contents. `BPR_CHECK` (below) finds them, since the
software rasterizer's VRAM is then compared with the GPU's.

## Options

| Call (before `init`) | Arguments |
|---|---|
| `bpr_backend_options(scale, msaa, full_colour)` | `scale` 1 to 8 times the PSP's 480 x 272, or 0 for enough to cover the display's height; `msaa` 1, 2, 4 or 8 samples (fewer if the GPU can't); `full_colour` nonzero leaves out dithering and 16-bit rounding. 1, 1, 0 draws what the PSP draws. If a game's worth of targets doesn't fit in GPU memory, `init` lowers MSAA, then the scale, and says so |
| `bpr_backend_anisotropy(samples)` | Anisotropic filtering, from any thread at any time, not only before init (from the next draw on): up to `samples` (1 to 16) along a slanted pixel's run of texels, the mip level from its short side (never coarser than the game's own choice). Linear filtering only; 1, the default, draws what the PSP draws |
| `bpr_backend_widescreen(max_aspect)` | Widescreen (below), from any thread at any time (from the next frame on): up to `max_aspect` (width / height, as `21 / 9.0f`; at most 8). 0, the default, draws what the PSP draws |
| `bpr_backend_widescreen_hud(mode)` | Where widescreen puts 2D (below), from any thread at any time: `BPR_HUD_MIDDLE`, the default, or `BPR_HUD_EDGES` |
| `bpr_backend_upscale(factor)` | Texture upscaling without a pack (below), from any thread at any time: the game's textures `factor` (2 to 4; more is taken as 4) times larger each way. 0 or 1, the default, leaves them at the game's size |
| `bpr_backend_textures(pack, dump)` | `pack`: a folder with `textures.ini` or hash-named images alone (or `textures.zip`, which needs `textures.ini`) in PPSSPP's format, or NULL; `dump`: a folder to save each decoded texture into under the name a pack would give it, or NULL. The README lists what a pack may hold |
| `bpr_backend_texture_packs(dirs, n)` | Several packs at once in place of `bpr_backend_textures`' one, `dirs[0]` looked in first: the first pack with a replacement for a texture wins, each keying it with its own `textures.ini`. A missing folder is skipped. It keeps the dump folder; `bpr_backend_textures` replaces these packs, so call that first |
| `bpr_backend_game(disc_id)` | The disc ID (`"ULUS10432"`), which picks a pack's per-game file |
| `bpr_backend_pipeline_cache(path)` | A file for the game's list of pipelines (one per game, somewhere writable such as `SDL_GetPrefPath`'s folder): those made while drawing are added, and at the next start a thread makes them in the background, so the first use of an effect doesn't stall while its pipeline compiles. The backend's `shutdown` stops that thread; call it before exiting |
| `bpr_backend_smooth(on)` | Frames in between the game's (below) |
| `bpr_backend_camera(capture, move)` | The camera hook for frames in between (below) |
| `bpr_backend_room(units_per_metre)` | The geometry-aware reverb (below), from any thread at any time; 0 turns it off |

A pack made for PPSSPP works unchanged, so a host can look for one where PPSSPP keeps them
(`memstick/PSP/TEXTURES/<disc ID>`) and let the player choose another folder.

## Widescreen

The PSP's 480 x 272 is already about 16:9, so widescreen is for wider displays (21:9, 32:9).
`bpr_backend_widescreen(max_aspect)` turns it on; a host with no setting of its own gets it from
`BPR_WIDE=<aspect>` (read at init when the host set none):

```c
bpr_backend_widescreen(21 / 9.0f);           /* up to 21:9; 0 turns it off */
```

It draws at the window's aspect when that is at least 3% wider than the PSP's, up to
`max_aspect`; without a window (headless), at `max_aspect`. The window reports its aspect as it
opens, so the first frames are drawn at it, not at `max_aspect`. The window's own present
(`bpr_window_*`) fits the picture at the aspect it was drawn at, read together with the picture,
so a frame is never shown at another frame's aspect.

VRAM, targets, copy-backs and textures stay as they are. Into a full-width buffer the game showed
in the last eight presents, with the whole width's scissor, 3D in perspective is squeezed toward
the screen's middle through its transform (x scale and the viewport's middle, times the PSP's
aspect over the drawn one), so what lay past the PSP's edges comes into the 480 columns, and the
window stretches it back out. That marks the buffer wide. While it is wide, 2D (and orthographic
3D) is squeezed about the middle too, so a HUD keeps the PSP's aspect, in the middle. Left as they
are: clears, anything across the whole width (a fade, an overlay), 2D textured from a buffer the
GPU drew (a copy of the frame), and anything before the buffer is wide. A colour clear or an
opaque 2D picture over the whole screen, or the CPU writing all of it (a movie), starts the buffer
over at the PSP's aspect, and a frame is shown at that aspect until 3D in perspective comes.
These keep an aspect instead:
- an opaque copy over the whole screen of a frame shown in the last eight presents takes that
  frame's aspect;
- a whole buffer the CPU writes after reading about as much of a picture drawn wide that frame (a
  CPU copy of the frame) keeps its aspect;
- a buffer made taller (its textures grown) keeps its own picture's aspect.

A texture read from bytes the CPU has rewritten since the GPU drew there is not taken for a copy
of a frame.

`bpr_backend_widescreen_hud(mode)` sets where 2D goes; a host with no setting of its own gets it
from `BPR_WIDE_HUD=edges` (read at init, while the mode is still the default):

```c
bpr_backend_widescreen_hud(BPR_HUD_EDGES);   /* HUD pieces at the sides stay at the sides */
```

- `BPR_HUD_MIDDLE`, the default: all 2D is squeezed about the screen's middle, as above.
- `BPR_HUD_EDGES`: a 2D draw wholly in the left 40% of the screen (x up to 192) is squeezed about
  the left edge, one wholly in the right 40% (x from 288) about the right edge, and the rest about
  the middle, so a HUD anchored to the PSP's edges stays at the wider screen's edges. It is
  opt-in because 2D drawn over the 3D (particles drawn as sprites) moves with it, away from the
  3D under it, and a line of text drawn a letter at a time across the 40% mark comes apart.

It is off whenever the software draws (`BPR_CHECK`, `BPR_SOFTWARE`), since VRAM is then the
software's; off, the output is unchanged. Its limits:
- A game culls what lies outside its own view, so objects at the sides can be missing or pop in.
- A game that draws its scene off screen and copies it to the shown buffer gets none.
- HUD elements anchored to the PSP's edges end up toward the middle unless the host picks
  `BPR_HUD_EDGES` for that game, which has limits of its own (above).
- A buffer the game has not shown yet (the first frames, a new buffer) is drawn at the PSP's
  aspect for its first frame.
- A copy of a squeezed frame that is blended or covers less than the whole screen, after a
  clear, is shown at the PSP's aspect.
- Squeezed 2D that maps one texel to one PSP pixel takes the nearest texel at a scale above 1,
  as it does unsqueezed, so where the squeeze times the scale is under 1 (at 2x, aspects past
  about 3.5, such as 32:9) it drops texel columns.

## Post-processing

`bpr_window_post(fxaa, sharpen, look)` adds the window's last passes over the picture. It can be
called from any thread at any time, and takes effect at the window's next present:

```c
#include "bpr/platform.h"

bpr_window_post(1, 0.5f, BPR_LOOK_CRT);      /* FXAA, half sharpening, the CRT look */
bpr_window_post(0, 0.0f, BPR_LOOK_NONE);     /* all off, the default */
```

| Argument | Effect |
|---|---|
| `fxaa` | Nonzero: FXAA over the picture at its own size (the scale it was drawn at), before it is scaled to the window. Only while the backend draws without MSAA; with MSAA it is skipped |
| `sharpen` | Contrast-adaptive sharpening as the picture is scaled, 0 (off) to 1 (strongest); values outside are clamped |
| `look` | `BPR_LOOK_NONE`, `BPR_LOOK_CRT` (scanlines for each PSP line, wider where brighter, and an aperture grille of red, green and blue columns) or `BPR_LOOK_LCD` (a darker grid between PSP pixels and each pixel's thirds tinted red, green and blue). Any other value is none |

At the PSP's size a look takes one colour per PSP line (CRT) or per PSP pixel (LCD); a picture
drawn at a higher scale keeps the detail the scale adds, under the lines or the grid. The LCD's
cells stay square under widescreen: 272 rows, and as many columns as square cells fit (480 at the
PSP's aspect, more when the picture is stretched wider). A look fades in with the window's size:
none at 2 window pixels per PSP line or fewer, full at 4 or more. F3 in the window cycles the look
(none, CRT, LCD) from the one in effect, a host's `bpr_window_post` made at the same moment
included, and leaves FXAA and sharpening as they are; the next `bpr_window_post` call replaces it.

A host with no setting of its own gets them from `BPR_POST`: comma-separated `fxaa`, `sharpen`
(0.5) or `sharpen=0..1`, `crt`, `lcd`, as `BPR_POST=fxaa,sharpen=0.3,lcd`. Words are matched
without regard to case, others are ignored, and of `crt` and `lcd` the last wins. It is read
when the window opens (and by `bpr_window_screenshot`), and only while the host has not called
`bpr_window_post`.

All are off by default; with all of them off, the window draws exactly as before. They draw only
what the window shows: VRAM, the backend's picture and `bpr_backend_screenshot` stay as drawn.

`bpr_window_screenshot(w, h)` gives the picture as a w x h window would show it: the bars, the
scaling filter (F2's; sharp bilinear by default) and the passes, as w x h RGBA8 pixels with alpha
opaque, which the caller frees. It draws through the same path as the window, at the aspect the
picture was drawn at. Call it on the game's thread after a present; it waits for the GPU. It works
without a window too, and returns NULL when the GPU did not draw the buffer shown. Its limits:
- It shows the frame the game presented, not the frames in between (`bpr_backend_smoothing`)
  the window may be showing.
- If the passes can't be made (their shaders or pipelines fail), the window and the screenshot
  fall back to the plain scale for the rest of the run (logged once).
- There is no SMAA; FXAA is the only anti-aliasing pass, and it is off under MSAA.

`bpr_demo --post LIST` (the same words as `BPR_POST`) turns the passes on and saves each frame
as `wNNNN.ppm` through `bpr_window_screenshot`, at `--shot WxH` (1920 x 1080 when `--post` is
given without it).

## Texture upscaling

`bpr_backend_upscale(factor)` draws the game's textures, every mip level, `factor` times larger
each way, without a texture pack. It can be called from any thread at any time; a host with no
setting of its own gets it from `BPR_UPSCALE=<factor>` (read at init, and only when the host has
not turned it on):

```c
bpr_backend_upscale(3);                      /* 3 times larger; 0 or 1 turns it off */
```

`factor` is 2 to 4 (more is taken as 4); 0 or 1, the default, leaves the textures at the game's
size. A change takes effect at the next textured draw and decodes every texture again (a pack's
images stay loaded). It is off whenever the software draws (`BPR_CHECK`, `BPR_SOFTWARE`), since
VRAM is then the software's.

The filter (`src/upscale.c`) is edge-directed in the manner of xBR and written for this library;
xBRZ's own code is GPL and is not used. Each texel becomes `factor` x `factor` pixels:
- Where the colours round a texel's corner say an edge runs diagonally past it, that corner is
  blended along the diagonal, so a staircase becomes a smooth slope.
- Inside a texel, colours blend toward neighbours that look alike, so a gradient stays smooth
  rather than banded in squares, and not toward ones that don't, so straight edges and text stay
  as sharp as the game drew them.
- Where alpha varies across a texture, it counts as coverage: transparent texels add no colour,
  whatever their RGB. A texture of one alpha throughout (all opaque, or all 0 where a game draws
  the RGB alone) has its RGB filtered as it is, so transparent texels keep their colour.
- Past a texture's edges the filter wraps round or takes the edge texel, as the texture is drawn.

Worker threads run the filter, a quarter of the cores (1 to 4), made at the first texture to
filter; the game's thread never waits for them. A decoded texture is drawn at the game's size, its
texels are copied to a worker, and the filtered levels go in at the next present (or at a texture
lookup 100 ms after the last present, for a host that draws several frames a present), as long as
the texture still holds the texels they were filtered from. So a new texture is drawn at the
game's size for a frame or a few. At most 256 textures, holding at most 256 MiB of texels, wait
for a worker; past that, a texture is drawn at the game's size and sent once it has held still
for 30 frames. A texture rewritten within 60 frames of its last decode (an animated one) is drawn
at the game's size until it holds still for 30 frames, since filtering it every frame would cost
too much. If no worker thread can be made, upscaling stays off for the rest of the run (logged).
Kingdom Hearts Birth by Sleep at 3x with `BPR_UPSCALE=3` and widescreen ran 4,206 game frames in
110 s against 4,251 without either.

Left at the game's size:
- a texture pack's images (a pack wins);
- videos (`psp_render_video`);
- textures built on the GPU from pictures it drew, and textures over a buffer it draws into;
- textures drawn with a colour test, whose exact colours the filter's in-between ones would miss
  (once drawn with one, a texture goes back to the game's texels from its next draw);
- a texture whose levels, upscaled, would pass 16 MiB;
- any texture that would take the texture cache's buffers past 1 GiB.

Its limits:
- In a tightly packed atlas, a tile's edges can take a little of the next tile.
- While upscaling, the wrap or clamp mode is part of a texture's cache key, so a texture drawn both
  ways is decoded and filtered twice.
- `bpr_backend_textures`' dump folder gets the game's texels, not the upscaled ones.

`bpr_demo --upscale N` draws the demo with it.

## Frames in between and the camera hook

`bpr_backend_smooth(1)` gives a display faster than the game's frame rate a new picture at every
refresh. With no hook, each primitive is drawn between its place in the last two frames, so the
picture runs one game frame late. A host that knows how the game moves its camera can give a hook
instead, and the 3D world is then drawn from where the camera is by then, with no delay:

```c
/* On the game's thread, as each frame is shown: is the camera moving by a rule the host
 * knows? Save what `move` needs in `state` (up to BPR_CAMERA_STATE bytes). */
static int capture(void *state);

/* On the window's thread, t game frames after that frame (0 to 1 and beyond): `from`, the
 * VIEW matrix the game drew its 3D world with, and `to`, the one for t (4x3, in the GE's
 * order). Return 0 to draw the frame as it is. */
static int move(const void *state, float t, float from[12], float to[12]);

bpr_backend_smooth(1);
bpr_backend_camera(capture, move);
```

Primitives drawn with `from` are drawn again with `to`; 2D stays as drawn. When a move has just
ended, the last frame is held rather than going back. Persona's recomp has one for its
first-person dungeon (`src/camera_persona.c` there), reading the game's own walk and turn state.

`BPR_REDRAW_CHECK=1` checks frames in between headless: each shown frame drawn again must match
the game's, and a frame the hook moved on by one game frame is compared with the game's next.

## The geometry-aware reverb

`bpr_backend_room(units_per_metre)` turns it on: the game's units in a metre (1 if the game
works in metres; a guess within a factor of two still gives a plausible room). From then on the
backend keeps the opaque 3D triangles it draws across frames and, every fourth frame, casts rays
from the camera through them in every direction to estimate the room round it. The host sends sound through it from its audio thread:

```c
bpr_backend_room(1.0f);                       /* the game's units are metres */
...
/* in the audio callback: send holds what the game sends to reverb, mix the output */
bpr_reverb(send, mix, frames, 44100);         /* adds the reverb of send into mix */
```

`send` is what should sound in the room: on the PSP, the voices a game gives a reverb send
(sceSasCore's `SetVolume` sends), not music played as a stream. psprecomp mixes those sends
and hands them to a hook while the game has its reverb on, and puts what comes back through the
effect volume the game sets, so a recomp built on it needs one more line:

```c
psp_sas_set_effect(bpr_reverb);               /* psprecomp's SAS reverb sends, into the room */
```

`bpr_backend_room_now()` gives the estimate (`size` in metres, `open` 0 to 1, `decay` in
seconds), from any thread. The reverb's level against the direct sound follows the room constant
(Sabine's reverberant field, from the surface round the listener at the room's size and its
absorption, with what is open taking all): a small closed room loud, a big hall quieter, open
ground nearly dry. In a recorded Monster Hunter
Freedom Unite play the village's reverb sits about 20 dB under the house's (10 dB before).

What it can't know: what the game never draws. A room counts once its walls have been drawn.
A ray that meets nothing counts as open where the game has shown that direction since the last
new place; one never in view counts by how much sky is open overhead (the rays within 45 degrees
of up that meet a surface facing down are a roof), so under a roof the walls behind a camera that
never turns count as walls not drawn, while under open sky they read as open. Every surface
absorbs the same. Up is where the world matrix takes a model's +y: a game whose models are up
along another axis gets walls facing +y left out as floor (reading a little more open) and its
real floor counted as walls. `BPR_ROOM_LOG=1` logs, about once a second and at each new place,
how the room was measured (`rays`, or `view` while the store fills), the triangles drawn and
kept, the estimate, and its cost: `(X ms on the drawing path, Y on the room's thread)`.

The rays are cast on a thread of their own ("bpr room"), started at the first estimate; the
drawing path only copies the frame's triangles and hands them over, and waits only if the last
estimate is still running. The room reaches the reverb one estimate (four shown frames) after the
frame it was measured in. The backend's shutdown stops the thread: call it on the game's thread
after its last present. If the thread can't be made, the estimate runs on the drawing path (logged
once), and the log's last field reads `Y more on it`.

## Testing a new game

`BPR_CHECK=1` has psprecomp's software rasterizer draw every primitive into VRAM as well and
compares the two after every frame. Every 120 frames, and whenever a frame is far off, it prints:

```
bpr check: frame 12359 mad 0.000 (0.00% of pixels off by >8); 12360 frames mean 0.000, worst 0.000 at 0
```

`mad` is the mean absolute difference per channel (0 to 255) over all of the target the frame
covered. At 1x without MSAA it should be 0.000; above 1x edges differ (each scale x scale block's
mean is compared with the software pixel), as they do with MSAA.

A way to bring a new game up:
1. Run it headless or in the window with `BPR_CHECK=1 BPR_CHECK_DIR=<folder>` (the folder must
   exist). Frames that differ are saved there as `fNNNNNN_gpu.ppm` and `fNNNNNN_sw.ppm` pairs
   (plus `fNNNNNN_gpu_<scale>x.ppm` when scaled: the first 20, from `BPR_CHECK_FROM`, differing
   by more than `BPR_CHECK_MIN`).
2. Read the report at exit (below): copy-backs with pixels unlike the software's, primitives drawn
   in software, and primitives drawn without their texture point at what differs.
3. Drive the game into its heavy scenes (battles, effects, menus over 3D) with an input script or
   saves, since title screens use little of the GE.
4. Run again without `BPR_CHECK` to measure: the check draws everything twice and copies pictures
   back to compare them, so its timings say nothing about the GPU path's.
5. Try the drivers on the platform (`SDL_GPU_DRIVER=direct3d12`, `vulkan` or `metal`) and, on a
   machine with two GPUs, `BPR_LOW_POWER=1` for the other vendor's.

A difference found this way is a gap in the renderer, not in the game: it is fixed in BPR, for
every game, rather than worked around in the host.

## Reading the report

`bpr_backend_report()` prints one line to stderr; call it at exit. Its parts:

| Part | Means |
|---|---|
| targets, pipelines | Framebuffers drawn into, and GPU pipelines built: the time spent making them while the game drew (all, and the slowest), and how many of the pipeline list's were made at start, and in what time |
| not drawn: N textures | Textured primitives whose texture couldn't be made, drawn without it |
| N primitives drawn in software | Mip levels past 1024 texels, and primitives past a target's stride that are as wide as it, have a vertex behind the eye or use depth of another stride: drawn by the software, one at a time |
| runs read their target | Draws the fixed function can't do, in runs that read the target in the shader |
| pictures copied back to VRAM | Copy-backs, each a wait on the GPU. Under `BPR_CHECK`, "pixels unlike the software's" should be 0 |
| depth buffers copied back | The same for depth |
| syncs for a target drawn over another's bytes | A target drawn over another's bytes (another stride or format over the same VRAM): its picture went to VRAM and the other target took those rows back before its next draw |
| textures, new layouts and depth buffers taken from the GPU instead | Reads the GPU served from its own copy of VRAM, with no wait |
| VRAM pages read back after | Pages of that copy read back later because the CPU side reached them |
| pack images let go for the budget | Texture-pack images let go over `BPR_PACK_MB` |
| s waiting on read-backs | All the time spent waiting on the GPU, depth's share, and the worst single frame's |

With frames in between on, a second line counts the frames kept, how many of them repaint only
part, how many redraws started from the picture before, and the GPU buffers renewed.

## Environment variables

| Variable | Effect |
|---|---|
| `BPR_CHECK=1` | Draws every primitive in the software too, compares every frame and every copy-back with it, and logs the difference (0 or empty: off) |
| `BPR_CHECK_DIR=<folder>` | With `BPR_CHECK=1`, saves the first 20 frames that differ, as PPM pairs (plus `fNNNNNN_gpu_<scale>x.ppm` when scaled; the folder must exist) |
| `BPR_CHECK_MIN` | A frame is saved when its mean difference is more than this (default 1) |
| `BPR_CHECK_FROM=<frame>` | The first frame to save (optional, default 0) |
| `BPR_SOFTWARE=1` | Draws every primitive in the software too, so VRAM stays exact, without the comparison |
| `BPR_REDRAW_CHECK=1` | Turns on frames in between and checks them headless |
| `BPR_REDRAW_DIR=<folder>` | With `BPR_REDRAW_CHECK=1`, saves 40 redrawn frames as PPM (from `BPR_CHECK_FROM`, default 0; the folder must exist) |
| `BPR_LOW_POWER=1` | Takes the low-power GPU where there are two, to test on another vendor's |
| `BPR_GPU_DEBUG=1` | Turns on SDL's GPU validation (on macOS, Apple's Metal validation layer); off by default |
| `BPR_WIDE=<aspect>` | Widescreen up to that aspect (`2.37` for 21:9), for a host with no setting of its own; read at init, and only when the host set none |
| `BPR_WIDE_HUD=edges` | With widescreen, 2D wholly in the left or right 40% of the screen kept at that edge (`BPR_HUD_EDGES`), for a host with no setting of its own; read at init, while the mode is still the default (`middle`) |
| `BPR_UPSCALE=<factor>` | Texture upscaling at that factor (2 to 4), for a host with no setting of its own; read at init, and only when the host has not turned it on |
| `BPR_POST=<list>` | The window's post-processing (comma-separated `fxaa`, `sharpen` or `sharpen=0..1`, `crt`, `lcd`), for a host with no setting of its own; read when the window opens, and only when the host set none |
| `BPR_PACK_MB` | The GPU memory budget for texture-pack images (default 512, 0 for no limit) |
| `BPR_ROOM_LOG=1` | With the reverb on, logs how the room was measured, about once a second and at each new place |
| `BPR_PACING=1` | On closing the window, prints the time between presents and the vblanks with no picture |
| `SDL_GPU_DRIVER` | SDL's own: `direct3d12`, `vulkan` or `metal`, with no fallback |
