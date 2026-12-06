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

#define BPR_VERSION "0.0.0"

/* The backend. A host calls bpr_backend.init(480, 272) and, if it returns 0,
 * psp_render_use(&bpr_backend). init fails, and the host keeps the software
 * backend, when no GPU takes DXIL or SPIR-V.
 *
 * At the PSP's resolution, the GPU draws every primitive into a render target
 * per VRAM framebuffer, and psprecomp's software rasterizer draws it into
 * guest VRAM as well, so VRAM stays exact for the game's CPU. The SDL3 window
 * (bpr/platform.h) shows the GPU's picture. BPR_CHECK=1 compares the two
 * every frame and logs the difference; BPR_CHECK_DIR=<folder> saves the
 * first 20 frames that differ by at least BPR_CHECK_MIN (mean absolute
 * difference, default 1) from frame BPR_CHECK_FROM on, as PPM pairs. */
extern const psp_render_backend bpr_backend;

/* Before init: draw at `scale` (1-8; 0 picks enough for the display's
 * height) times the PSP's resolution, with
 * `msaa` samples (1, 2, 4 or 8; less if the GPU can't), and with
 * `full_colour` dithering and 16-bit framebuffer rounding left out. The
 * defaults, 1, 1 and 0, draw what the PSP draws; BPR_CHECK compares each
 * scale x scale block's mean with the software pixel. */
void bpr_backend_options(int scale, int msaa, int full_colour);

/* Before init: a texture pack in PPSSPP's format to draw with (a folder
 * with textures.ini and PNG images; NULL for none), and a folder to save each
 * new texture into under the name a pack would give it (NULL for none). A
 * pack's images replace the texture as the GPU draws it; the software
 * rasterizer and BPR_CHECK keep the original. */
void bpr_backend_textures(const char *pack_dir, const char *dump_dir);

/* Prints to stderr what the backend could not draw exactly. */
void bpr_backend_report(void);

#ifdef __cplusplus
}
#endif

#endif
