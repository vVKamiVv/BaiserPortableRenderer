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

/* The backend, selected by name ("baiser") through psprecomp's adapter.
 * Not implemented yet: init() fails, so a host keeps the software backend. */
extern const psp_render_backend bpr_backend;

#ifdef __cplusplus
}
#endif

#endif
