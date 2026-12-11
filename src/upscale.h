/* SPDX-License-Identifier: MPL-2.0 */
/* Texture upscaling without a pack (src/upscale.c). */
#ifndef BPR_UPSCALE_H
#define BPR_UPSCALE_H

#include <stdint.h>

enum {
    BPR_UP_CLAMP_U = 1,     /* past the left and right edges, the edge texel (else it wraps round) */
    BPR_UP_CLAMP_V = 2,     /* likewise top and bottom */
};

/* w x h texels (0xAABBGGRR) n times larger each way (n 1..8), malloc'd: free() it. NULL on a
 * bad size or no memory. */
uint32_t *bpr_upscale(const uint32_t *src, int w, int h, int n, int flags);

#endif
