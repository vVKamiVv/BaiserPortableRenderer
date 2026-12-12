/* SPDX-License-Identifier: MPL-2.0 */
/* BaiserPortableRenderer -- a GPU backend for psprecomp's GE interpreter.
 *
 * psprecomp walks the display lists and hands assembled primitives plus the
 * GE state to a backend (psprecomp/render.h). This library is one such
 * backend. The interpreter and psprecomp's software rasterizer, the reference
 * every frame is checked against, stay in psprecomp.
 */
#ifndef BPR_H
#define BPR_H

#include "psprecomp/render.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BPR_VERSION "0.2.0"

/* The backend. A host calls bpr_backend.init(480, 272) and, if it returns 0,
 * psp_render_use(&bpr_backend). init fails, and the host keeps the software
 * backend, when no GPU takes DXIL, SPIR-V or MSL; where a Direct3D 12 device can't
 * be made, it takes Vulkan.
 *
 * The GPU draws every primitive into a render target per VRAM framebuffer,
 * and the SDL3 window (bpr/platform.h) shows that. Guest VRAM gets the GPU's
 * picture (at 1x) when something reads a framebuffer (psp_render_vram_access
 * with write 0: the CPU through psp_read, a block transfer, a host screenshot;
 * reported before it happens), within the box the GPU drew into since, and what
 * the CPU writes there goes back to the GPU. Depth goes to VRAM the same way. A
 * texture over pictures or depth the GPU drew is built from a copy of VRAM on
 * the GPU where it can be, with no read-back. BPR_SOFTWARE=1 has
 * psprecomp's software rasterizer draw every primitive into VRAM as well, so
 * VRAM stays exact; it also starts at the first primitive the GPU path leaves
 * to it. BPR_CHECK=1 turns it on (0 or empty: off) and compares the two pictures every frame,
 * logging the difference; BPR_CHECK_DIR=<folder> saves the
 * first 20 frames that differ by more than BPR_CHECK_MIN (mean absolute
 * difference, default 1) from frame BPR_CHECK_FROM on, as PPM pairs. */
extern const psp_render_backend bpr_backend;

/* Before init: draw at `scale` (1-8; 0 picks enough for the display's
 * height) times the PSP's resolution, with
 * `msaa` samples (1, 2, 4 or 8; less if the GPU can't), and with
 * `full_colour` dithering and 16-bit framebuffer rounding left out. The
 * defaults, 1, 1 and 0, draw what the PSP draws; BPR_CHECK compares each
 * scale x scale block's mean with the software pixel. */
void bpr_backend_options(int scale, int msaa, int full_colour);

/* Anisotropic filtering, from any thread at any time (from the next draw
 * on): a linearly filtered texture seen at a slant takes up to `samples`
 * (1-16) along the pixel's long run of texels, so it stays sharp and doesn't
 * shimmer. The mip level comes from the run's short side: a texture pack's
 * outright, the game's own levels never coarser than that. 1, the default,
 * draws what the PSP draws. Nearest filtering and video frames are left as
 * they are. */
void bpr_backend_anisotropy(int samples);

/* Widescreen, opt-in, from any thread at any time (from the next frame on): up
 * to `max_aspect` (width / height, as 21 / 9.0f or 32 / 9.0f; at most 8) at the
 * window's aspect when that is at least 3% wider than the PSP's (480 x 272,
 * about 16:9), or at `max_aspect` without a window. 3D is squeezed toward the
 * middle through its transform, so more of the scene fits the PSP's 480
 * columns, and the window stretches the picture back out; 2D drawn after it (a
 * HUD) keeps the PSP's aspect in the middle, and a frame cleared with no 3D
 * after is shown at the PSP's aspect. VRAM holds the squeezed picture. Only
 * into a full-width buffer the game shows, with the whole width's scissor: a
 * game drawing its scene off screen and copying it gets none. A game culls
 * what lies outside its own view, so the sides can miss objects. 0, the
 * default, draws what the PSP draws (before init, 0 leaves the BPR_WIDE
 * environment variable to set it); off while the software draws (BPR_CHECK,
 * BPR_SOFTWARE). */
void bpr_backend_widescreen(float max_aspect);

/* Where widescreen puts 2D (a HUD), from any thread at any time:
 * BPR_HUD_MIDDLE, the default, keeps it at the PSP's aspect in the middle;
 * BPR_HUD_EDGES keeps each draw wholly in the left or right 40% of the screen
 * at that edge of the wider screen, and the rest in the middle. For a game
 * whose HUD hugs the screen's edges; a line of text drawn a letter at a time
 * across that 40% mark would come apart. Before init, the BPR_WIDE_HUD
 * environment variable (middle or edges) sets it. */
enum { BPR_HUD_MIDDLE = 0, BPR_HUD_EDGES = 1 };
void bpr_backend_widescreen_hud(int mode);

/* Texture upscaling without a pack, from any thread at any time: the game's
 * textures, every mip level, drawn `factor` times larger each way (2 to 4; 0
 * or 1 off, the default), through an edge-directed filter in the manner of
 * xBR: diagonal edges smoothed, gradients, straight edges and text kept as
 * they were. Worker threads filter them (a quarter of the cores, 1 to 4), so
 * the game's thread never waits: a texture is drawn at the game's size until
 * its turn comes, a frame or a few later, and one rewritten within 60 frames
 * of its last decode once it has held still for 30. Left at the game's size:
 * a pack's images (which win), videos, pictures the GPU drew and textures
 * over a buffer it draws into, textures drawn with a colour test (whose
 * exact colours the filter's in-between ones would miss), one past 16 MiB
 * upscaled, and every texture once the decoded textures hold 1 GiB. A tight
 * atlas can take a little of the next tile at its edges. A change decodes
 * every texture again. Before init, 0 leaves the BPR_UPSCALE environment
 * variable to set it. Off while the software draws (BPR_CHECK, BPR_SOFTWARE). */
void bpr_backend_upscale(int factor);

/* Before init: a texture pack in PPSSPP's format to draw with (a folder
 * with textures.ini, or textures.zip, and PNG, DDS, KTX2 or ZIM images; NULL
 * for none), and a folder to save each new texture into under the name a
 * pack would give it (NULL for none). A pack's images replace the texture as
 * the GPU draws it; the software rasterizer and BPR_CHECK keep the original. */
void bpr_backend_textures(const char *pack_dir, const char *dump_dir);

/* Before init: several texture packs at once, dirs[0] looked in first: for
 * each texture the first pack with a replacement wins, each pack keying it
 * with its own textures.ini settings. A folder that doesn't exist is
 * skipped. This replaces the packs set before, and bpr_backend_textures
 * replaces these (with one pack, or none for NULL): to have a dump folder
 * too, call bpr_backend_textures(NULL, dump) first. */
void bpr_backend_texture_packs(const char *const *dirs, int n);

/* Before init: the game's disc ID ("ULUS10432"), which picks a pack's
 * per-game file from its [games] section. */
void bpr_backend_game(const char *disc_id);

/* Before init: a file to keep the game's list of pipelines in (one per draw
 * state the GPU needs: blending, depth, write mask), NULL for none. Each one
 * made while the game draws goes on the list; at the next init a thread makes
 * the listed ones in the background, so the first draw that needs one doesn't
 * wait for it to be compiled (up to most of a second each on Vulkan, after a
 * driver or renderer update empties the driver's own cache). One file per
 * game; a damaged one, or one from another version, starts afresh. The
 * backend's shutdown stops that thread (and the reverb's, bpr_backend_room):
 * call it before exiting, on the game's thread after its last present. */
void bpr_backend_pipeline_cache(const char *path);

/* Before init: frames in between the game's (on), so a display faster than
 * the game's frame rate gets a new picture every refresh. Each frame the game
 * shows is kept; the window draws it again for each refresh, either with
 * every primitive between its place in the frame before and in this one
 * (interpolation: the picture runs one game frame late), or, while the host's
 * camera hook (bpr_backend_camera) says the camera moves by a known rule,
 * with the 3D world seen from where the camera is by then (no delay). 2D is
 * moved between its places in the first case and drawn as it was in the
 * second. BPR_REDRAW_CHECK=1 turns it on and checks it headless. */
void bpr_backend_smooth(int on);

/* The state a camera hook keeps per frame. */
#define BPR_CAMERA_STATE 256

/* On the game's thread, as each frame is shown: whether the camera is moving
 * by a rule the host knows, and what `move` needs to follow it, saved in
 * `state` (BPR_CAMERA_STATE bytes). */
typedef int (*bpr_camera_capture)(void *state);
/* On the window's thread, for t game frames after that frame was shown (0 to
 * 1 and beyond): `from`, the VIEW matrix the game drew its 3D world with, and
 * `to`, the one for t; 4x3 in the GE's order. Primitives drawn with `from`
 * are drawn again with `to`. Returns 0 to draw the frame as it is. */
typedef int (*bpr_camera_move)(const void *state, float t, float from[12], float to[12]);
/* Before init: the host's camera hook, for bpr_backend_smooth. */
void bpr_backend_camera(bpr_camera_capture capture, bpr_camera_move move);

/* The picture the game last presented, as the GPU drew it: *w x *h (480 x 272
 * times the scale; with widescreen, stretched to its aspect) RGBA8 pixels, row by row, alpha opaque; free() it. NULL when
 * the GPU did not draw the buffer shown, or with no GPU or a failed read. On
 * the game's thread, after a present: it waits for the GPU. */
uint32_t *bpr_backend_screenshot(int *w, int *h);

/* Geometry-aware reverb (opt-in): with units_per_metre > 0 (the game's units in a metre; 0 turns
 * it off and makes the room open again), the backend keeps the opaque 3D triangles drawn into the
 * picture presented (transformed, depth tested and written) across frames, and every fourth
 * shown frame casts 128 rays from the camera through them; floor (what faces the world's up)
 * encloses nothing. What they meet sets a reverb for the sound a host sends to it (a game's
 * reverb sends). The rays are cast on a thread of their own, off the game's, so the room reaches
 * the reverb one estimate (four shown frames) after the frame it was measured in. Before or after
 * init, from any thread. */
void bpr_backend_room(float units_per_metre);

typedef struct {
    float size;     /* the mean distance to what the rays met, floor aside, in metres */
    float open;     /* the share of rays, floor aside, that met nothing within 100 m, 0 to 1 */
    float decay;    /* the reverb's decay to -60 dB, in seconds (0: none) */
} bpr_room;

/* The room as last estimated, eased over a few frames; { 0, 1, 0 } (open, no reverb) before the
 * first estimate and while off. Any thread. */
bpr_room bpr_backend_room_now(void);

/* frames of stereo 16-bit sound (send, left and right interleaved) through the reverb for the
 * room now, added into mix (the same layout, clipped to 16 bits; send and mix may be the same
 * buffer). rate in Hz: delays are kept in full up to 48 kHz, and a new rate starts the reverb
 * afresh. No decay or all open: nothing is added. One reverb: call it from one thread (the audio
 * thread) at a time. */
void bpr_reverb(const int16_t *send, int16_t *mix, int frames, int rate);

/* Prints to stderr what the backend could not draw exactly, what it copied back
 * to VRAM or took on the GPU instead, and the time spent waiting on read-backs. */
void bpr_backend_report(void);

#ifdef __cplusplus
}
#endif

#endif
