/* SPDX-License-Identifier: MPL-2.0 */
/* bpr_upscale: flat areas and straight edges stay as they are, a diagonal edge is smoothed,
 * transparent texels add no colour, a texture of one alpha keeps its RGB. */
#include "upscale.h"

#include <stdio.h>
#include <stdlib.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

#define RED   0xFF0000FFu
#define BLUE  0xFFFF0000u
#define CLEAR 0x00FFFFFFu   /* transparent, with white RGB that must not bleed */

int main(void) {
    /* Flat: unchanged at every n. */
    uint32_t flat[16];
    for (int i = 0; i < 16; i++) flat[i] = RED;
    for (int n = 1; n <= 4; n++) {
        uint32_t *o = bpr_upscale(flat, 4, 4, n, 0);
        int same = 1;
        for (int i = 0; i < 16 * n * n; i++) same &= o[i] == RED;
        CHECK(same, "flat at %dx changed", n);
        free(o);
    }

    /* A vertical edge (left red, right blue): a straight edge, each output pixel one or the other. */
    uint32_t vert[64];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) vert[y * 8 + x] = x < 4 ? RED : BLUE;
    uint32_t *o = bpr_upscale(vert, 8, 8, 4, BPR_UP_CLAMP_U | BPR_UP_CLAMP_V);
    int straight = 1;
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) straight &= o[y * 32 + x] == (x < 16 ? RED : BLUE);
    CHECK(straight, "a straight edge was blended");
    free(o);

    /* A diagonal staircase (red below the diagonal): smoothed, with blended pixels along it, while
     * texels far from it stay pure. */
    uint32_t diag[64];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) diag[y * 8 + x] = x <= y ? RED : BLUE;
    o = bpr_upscale(diag, 8, 8, 4, BPR_UP_CLAMP_U | BPR_UP_CLAMP_V);
    int mixed = 0, changed = 0;
    for (int i = 0; i < 32 * 32; i++) {
        const uint32_t was = diag[(i / 32 / 4) * 8 + (i % 32) / 4];
        mixed += o[i] != RED && o[i] != BLUE;
        changed += o[i] != was;
    }
    CHECK(mixed > 0 && changed > 0, "a diagonal edge was left as steps (%d mixed, %d changed)", mixed, changed);
    CHECK(o[31 * 32 + 0] == RED && o[0 * 32 + 31] == BLUE, "corners far from the edge changed");
    free(o);

    /* Transparent texels' RGB: a red shape on transparent white blends only toward red, its alpha
     * falling, never toward white. */
    uint32_t spr[64];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) spr[y * 8 + x] = x <= y ? RED : CLEAR;
    o = bpr_upscale(spr, 8, 8, 4, BPR_UP_CLAMP_U | BPR_UP_CLAMP_V);
    int bleed = 0, soft = 0;
    for (int i = 0; i < 32 * 32; i++) {
        const uint32_t a = o[i] >> 24;
        if (a > 0 && a < 255) soft++;
        if (a > 0 && ((o[i] >> 8 & 255) > 8 || (o[i] >> 16 & 255) > 8)) bleed++;
    }
    CHECK(soft > 0, "the shape's diagonal edge has no partial alpha");
    CHECK(bleed == 0, "%d pixels took colour from transparent texels", bleed);
    free(o);

    /* A gentle ramp (grey steps of 8): smooth, not squares; each row rises monotonically. */
    uint32_t ramp[64];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) { const uint32_t g = 64u + 8u * (uint32_t)x; ramp[y * 8 + x] = 0xFF000000u | g << 16 | g << 8 | g; }
    o = bpr_upscale(ramp, 8, 8, 4, BPR_UP_CLAMP_U | BPR_UP_CLAMP_V);
    int levels = 0, mono = 1;
    for (int x = 1; x < 32; x++) {
        const int a = (int)(o[16 * 32 + x - 1] & 255), b = (int)(o[16 * 32 + x] & 255);
        levels += a != b;
        mono &= b >= a;
    }
    CHECK(levels > 20 && mono, "the ramp is banded (%d steps across 32 pixels) or not monotonic", levels);
    free(o);

    /* Alpha 0 throughout (a game drawing the RGB alone): the RGB kept, a flat image unchanged and
     * a red/blue edge as hard as with alpha 255. */
    uint32_t zero[16];
    for (int i = 0; i < 16; i++) zero[i] = 0x00FFFFFFu;
    o = bpr_upscale(zero, 4, 4, 2, 0);
    int kept = 1;
    for (int i = 0; i < 64; i++) kept &= o[i] == 0x00FFFFFFu;
    CHECK(kept, "alpha-0 texels lost their RGB");
    free(o);
    uint32_t zvert[64];
    for (int i = 0; i < 64; i++) zvert[i] = vert[i] & 0x00FFFFFFu;
    o = bpr_upscale(zvert, 8, 8, 4, BPR_UP_CLAMP_U | BPR_UP_CLAMP_V);
    straight = 1;
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) straight &= o[y * 32 + x] == ((x < 16 ? RED : BLUE) & 0x00FFFFFFu);
    CHECK(straight, "an alpha-0 edge was blended");
    free(o);

    /* An odd factor on an odd, non-square size: flat stays flat, and the middle output pixel of each
     * texel is the texel itself. */
    uint32_t odd[5 * 3];
    for (int i = 0; i < 15; i++) odd[i] = RED;
    odd[7] = BLUE;
    o = bpr_upscale(odd, 5, 3, 3, BPR_UP_CLAMP_U | BPR_UP_CLAMP_V);
    CHECK(o[0] == RED && o[(1 * 3 + 1) * 15 + 2 * 3 + 1] == BLUE, "3x of a 5x3 texture misplaced its texels");
    free(o);

    CHECK(bpr_upscale(diag, 8, 8, 9, 0) == NULL && bpr_upscale(diag, 0, 8, 2, 0) == NULL, "bad sizes accepted");
    printf(fails ? "upscale: %d failed\n" : "upscale: ok\n", fails);
    return fails != 0;
}
