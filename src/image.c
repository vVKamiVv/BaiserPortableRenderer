/* SPDX-License-Identifier: MPL-2.0 */
/* DDS and ZIM images for texture packs, decoded to 0xAABBGGRR texels; KTX2
 * goes to ktx2.cpp. The formats are as PPSSPP's texture replacer reads them:
 * DDS with BC1, BC2, BC3 (DXT1/3/5 FourCCs) or BC7 (a DX10 header) and its
 * own mip levels; ZIM as RGBA8888, raw, zlib or zstd, one level. */

#include "bcdec.h"                      /* its implementation: baiser_deps' bcdec.c */
#include "miniz.h"
#include "texpack.h"
#include "zstd.h"

#include <stdlib.h>
#include <string.h>

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- DDS ----------------------------------------------------------------- */

enum { BC_NONE, BC1, BC2, BC3, BC7 };

typedef struct { int w, h, levels, bc; size_t data; } dds;

static int dds_header(const uint8_t *d, size_t n, dds *o) {
    if (n < 128 || memcmp(d, "DDS ", 4) != 0 || !(le32(d + 80) & 0x4)) return 0;   /* FourCC formats only */
    o->h = (int)le32(d + 12);
    o->w = (int)le32(d + 16);
    o->levels = (int)le32(d + 28);
    if (o->levels == 0) o->levels = 1;          /* no mip count: the one level */
    o->data = 128;
    const uint8_t *cc = d + 84;
    o->bc = !memcmp(cc, "DXT1", 4) ? BC1 : !memcmp(cc, "DXT3", 4) ? BC2 : !memcmp(cc, "DXT5", 4) ? BC3 : BC_NONE;
    if (!memcmp(cc, "DX10", 4)) {
        if (n < 148) return 0;
        const uint32_t f = le32(d + 128);
        o->bc = f == 71 || f == 72 ? BC1 : f == 74 || f == 75 ? BC2 : f == 77 || f == 78 ? BC3 : f == 98 || f == 99 ? BC7 : BC_NONE;
        o->data = 148;
    }
    return o->bc != BC_NONE && o->w > 0 && o->h > 0 && o->w <= 16384 && o->h <= 16384 && o->levels >= 1 && o->levels <= 16;
}

static int dim(int v, int l) { return v >> l > 0 ? v >> l : 1; }

static size_t dds_level_bytes(const dds *o, int l) {
    return (size_t)(dim(o->w, l) + 3) / 4 * (size_t)((dim(o->h, l) + 3) / 4) * (o->bc == BC1 ? 8u : 16u);
}

static uint32_t *dds_decode(const uint8_t *d, size_t n, int level, int *w, int *h) {
    dds o;
    if (!dds_header(d, n, &o) || level < 0 || level >= o.levels) return NULL;
    size_t off = o.data;
    for (int l = 0; l < level; l++) off += dds_level_bytes(&o, l);
    if (off > n || dds_level_bytes(&o, level) > n - off) return NULL;
    const int lw = dim(o.w, level), lh = dim(o.h, level), bw = (lw + 3) / 4, bh = (lh + 3) / 4;
    uint32_t *px = malloc((size_t)bw * 16 * (size_t)bh * 4);       /* whole blocks, cut to size below */
    if (!px) return NULL;
    const uint8_t *src = d + off;
    const int pitch = bw * 16;                  /* bytes a row of texels */
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            uint32_t *dst = px + (size_t)by * 4 * (size_t)bw * 4 + (size_t)bx * 4;
            switch (o.bc) {
            case BC1: bcdec_bc1(src, dst, pitch); src += 8; break;
            case BC2: bcdec_bc2(src, dst, pitch); src += 16; break;
            case BC3: bcdec_bc3(src, dst, pitch); src += 16; break;
            default:  bcdec_bc7(src, dst, pitch); src += 16; break;
            }
        }
    if (lw != bw * 4)
        for (int y = 0; y < lh; y++) memmove(px + (size_t)y * lw, px + (size_t)y * bw * 4, (size_t)lw * 4);
    *w = lw;
    *h = lh;
    return px;
}

/* ---- ZIM ----------------------------------------------------------------- */

static int zim_header(const uint8_t *d, size_t n, int *w, int *h) {
    if (n < 16 || memcmp(d, "ZIMG", 4) != 0 || (le32(d + 12) & 15) != 0) return 0;     /* RGBA8888 only */
    *w = (int)le32(d + 4);
    *h = (int)le32(d + 8);
    return *w > 0 && *h > 0 && *w <= 16384 && *h <= 16384;
}

static uint32_t *zim_decode(const uint8_t *d, size_t n, int *w, int *h) {
    if (!zim_header(d, n, w, h)) return NULL;
    const uint32_t flags = le32(d + 12);
    const size_t want = (size_t)*w * (size_t)*h * 4;
    uint32_t *px = malloc(want);
    if (!px) return NULL;
    int ok;
    if (flags & 0x100) {
        mz_ulong got = (mz_ulong)want;
        ok = mz_uncompress((unsigned char *)px, &got, d + 16, (mz_ulong)(n - 16)) == MZ_OK && got == want;
    } else if (flags & 0x1000) {
        ok = ZSTD_decompress(px, want, d + 16, n - 16) == want;
    } else {
        ok = n - 16 >= want;
        if (ok) memcpy(px, d + 16, want);
    }
    if (!ok) { free(px); return NULL; }
    return px;
}

/* ---- any ----------------------------------------------------------------- */

int bpr_image_levels(const uint8_t *d, size_t n) {
    dds o;
    int w, h;
    if (dds_header(d, n, &o)) return o.levels;
    if (zim_header(d, n, &w, &h)) return 1;
    return bpr_ktx2_levels(d, n);
}

uint32_t *bpr_image_decode(const uint8_t *d, size_t n, int level, int *w, int *h) {
    if (n >= 4 && !memcmp(d, "DDS ", 4)) return dds_decode(d, n, level, w, h);
    if (n >= 4 && !memcmp(d, "ZIMG", 4)) return level ? NULL : zim_decode(d, n, w, h);
    return bpr_ktx2_decode(d, n, level, w, h);
}
