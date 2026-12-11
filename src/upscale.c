/* SPDX-License-Identifier: MPL-2.0 */
/* Texture upscaling without a texture pack (bpr_backend_upscale): an edge-directed filter in
 * the manner of Hyllian's xBR, written for this library. Each texel becomes n x n; at each of
 * its four corners, where the colours around say an edge runs diagonally past the corner
 * (the corner's two neighbours alike, the texel and the one across the corner not), the
 * corner's part is blended toward those neighbours along that diagonal, antialiased by how far
 * each output pixel lies past it. Inside a texel, colours blend linearly toward neighbours
 * that look alike (a gradient stays smooth, not banded in squares) and not at all toward ones
 * that don't, so straight edges and text stay as sharp as the game drew them. */

#include "upscale.h"

#include <stdlib.h>

/* 0xAABBGGRR, as the decoded textures are. */
static int ch(uint32_t c, int s) { return (int)(c >> s) & 255; }

/* aw: alpha varies across the texture, so it is coverage: colours are weighted by it (fully
 * transparent texels alike whatever their RGB, which adds nothing to a blend). With one alpha
 * throughout (all opaque, or all 0 where a game draws the RGB alone) RGB counts as it is. */
typedef struct { const uint32_t *px; int w, h, cu, cv, aw; } img;

/* How unlike two texels look: luma counts most, then the two colour differences, plus alpha. */
static int dist(const img *m, uint32_t a, uint32_t b) {
    const int aa = m->aw ? ch(a, 24) : 255, ab = m->aw ? ch(b, 24) : 255;
    const int r = (ch(a, 0) * aa - ch(b, 0) * ab) >> 8, g = (ch(a, 8) * aa - ch(b, 8) * ab) >> 8;
    const int bl = (ch(a, 16) * aa - ch(b, 16) * ab) >> 8;
    const int y = (r * 77 + g * 150 + bl * 29) >> 8;
    const int u = bl - y, v = r - y;
    return 2 * abs(y) + abs(u) / 2 + abs(v) / 2 + 2 * abs(ch(a, 24) - ch(b, 24));
}

#define ALIKE 48        /* dist below this: the same colour for the filter */

/* a toward b by t/256: premultiplied by alpha where alpha is coverage, else channel by channel. */
static uint32_t mix(const img *m, uint32_t a, uint32_t b, int t) {
    if (t <= 0 || a == b) return a;
    const int aa = ch(a, 24), ab = ch(b, 24);
    const int al = aa + (ab - aa) * t / 256;
    uint32_t o = (uint32_t)al << 24;
    for (int s = 0; s < 24; s += 8) {
        int c;
        if (m->aw && al > 0) c = (ch(a, s) * aa + (ch(b, s) * ab - ch(a, s) * aa) * t / 256 + al / 2) / al;
        else c = ch(a, s) + (ch(b, s) - ch(a, s)) * t / 256;
        o |= (uint32_t)(c > 255 ? 255 : c) << s;
    }
    return o;
}

static uint32_t at(const img *m, int x, int y) {
    if (m->cu) x = x < 0 ? 0 : x >= m->w ? m->w - 1 : x;
    else x = ((x % m->w) + m->w) % m->w;
    if (m->cv) y = y < 0 ? 0 : y >= m->h ? m->h - 1 : y;
    else y = ((y % m->h) + m->h) % m->h;
    return m->px[(size_t)y * m->w + x];
}

/* For texel (x, y)'s corner toward (dx, dy) (each -1 or 1): the colour its corner takes, or
 * nothing (returns 0). xBR's test, turned to that corner: e the texel, f and h its neighbours
 * beside the corner, i the one across it; the edge runs f-h when the differences across that
 * diagonal (wa) are smaller than those along the other (wb). */
static int corner(const img *m, int x, int y, int dx, int dy, uint32_t *out) {
    const uint32_t e = at(m, x, y), f = at(m, x + dx, y), h = at(m, x, y + dy), i = at(m, x + dx, y + dy);
    const int ef = dist(m, e, f), eh = dist(m, e, h);
    if (ef < ALIKE || eh < ALIKE) return 0;     /* no edge here: e runs on that way */
    const uint32_t c = at(m, x + dx, y - dy), g = at(m, x - dx, y + dy);
    const uint32_t f4 = at(m, x + 2 * dx, y), h5 = at(m, x, y + 2 * dy);
    const uint32_t b = at(m, x, y - dy), d = at(m, x - dx, y);
    const uint32_t i4 = at(m, x + 2 * dx, y + dy), i5 = at(m, x + dx, y + 2 * dy);
    const int wa = dist(m, e, c) + dist(m, e, g) + dist(m, i, f4) + dist(m, i, h5) + 4 * dist(m, h, f);
    const int wb = dist(m, h, d) + dist(m, h, i5) + dist(m, f, i4) + dist(m, f, b) + 4 * dist(m, e, i);
    if (wa >= wb) return 0;
    *out = ef <= eh ? f : h;
    return 1;
}

uint32_t *bpr_upscale(const uint32_t *src, int w, int h, int n, int flags) {
    if (!src || w <= 0 || h <= 0 || n < 1 || n > 8) return NULL;
    const int ow = w * n;
    uint32_t *dst = malloc((size_t)ow * (size_t)h * (size_t)n * 4);
    if (!dst) return NULL;
    img m = { src, w, h, (flags & BPR_UP_CLAMP_U) != 0, (flags & BPR_UP_CLAMP_V) != 0, 0 };
    for (size_t i = 1; i < (size_t)w * h && !m.aw; i++) m.aw = (src[i] >> 24) != (src[0] >> 24);
    /* Per output pixel of a texel: its weights toward the neighbours of its quadrant (0..128),
     * and how far past each corner's diagonal it lies (0..256, see below). */
    int wx[8], cov[4][64];
    for (int k = 0; k < n; k++) wx[k] = abs((2 * k + 1 - n) * 128 / n);
    for (int q = 0; q < 4; q++)
        for (int j = 0; j < n; j++)
            for (int k = 0; k < n; k++) {
                /* Output pixel (k, j)'s centre, in texels from the corner's far side: the corner's
                 * diagonal passes half a texel in from the corner; past it the corner's colour,
                 * across a band an output pixel wide. */
                const float px = (k + 0.5f) / (float)n, py = (j + 0.5f) / (float)n;
                const float sx = q & 1 ? px : 1.0f - px, sy = q & 2 ? py : 1.0f - py;
                const float a = (sx + sy - 1.5f) * 0.70710678f * (float)n + 0.5f;
                cov[q][j * n + k] = a <= 0.0f ? 0 : a >= 1.0f ? 256 : (int)(a * 256.0f + 0.5f);
            }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint32_t e = src[(size_t)y * w + x];
            uint32_t *o = dst + (size_t)y * n * ow + (size_t)x * n;
            /* The eight neighbours, one unlike e standing in as e. */
            uint32_t nb[3][3];
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    const uint32_t c = dx || dy ? at(&m, x + dx, y + dy) : e;
                    nb[dy + 1][dx + 1] = dist(&m, e, c) < ALIKE ? c : e;
                }
            /* Bilinear from the texel's four nearest. */
            for (int j = 0; j < n; j++)
                for (int k = 0; k < n; k++) {
                    const int sx = 2 * k + 1 < n ? 0 : 2, sy = 2 * j + 1 < n ? 0 : 2;
                    o[(size_t)j * ow + k] = mix(&m, mix(&m, e, nb[1][sx], wx[k]), mix(&m, nb[sy][1], nb[sy][sx], wx[k]), wx[j]);
                }
            for (int q = 0; q < 4; q++) {
                uint32_t to;
                if (!corner(&m, x, y, q & 1 ? 1 : -1, q & 2 ? 1 : -1, &to)) continue;
                for (int j = 0; j < n; j++)
                    for (int k = 0; k < n; k++)
                        if (cov[q][j * n + k]) o[(size_t)j * ow + k] = mix(&m, o[(size_t)j * ow + k], to, cov[q][j * n + k]);
            }
        }
    return dst;
}
