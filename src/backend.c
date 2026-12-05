/* The GPU backend, at the PSP's own resolution. See include/bpr/bpr.h.
 *
 * Every primitive is drawn twice: by the GPU into a render target per VRAM
 * framebuffer, and by psprecomp's software rasterizer into guest VRAM. VRAM
 * therefore stays exact for whatever the game's CPU reads, and the two
 * pictures can be compared frame by frame (BPR_CHECK). The window shows the
 * GPU's.
 *
 * Primitives are collected into one vertex buffer and a list of draws, and
 * sent to the GPU when the game presents a frame or the buffers fill: one
 * command buffer, recorded and submitted on the calling thread. */

#include "bpr/bpr.h"
#include "internal.h"
#include "prims.h"
#include "psprecomp/mem.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shaders/ge_dxil.h"
#include "shaders/ge_spirv.h"

#define TW 512              /* every render target: the widest PSP framebuffer */
#define TH 272
#define MAX_VERTS   (1 << 16)
#define MAX_DRAWS   8192
#define MAX_TARGETS 8
#define MAX_ZBUFS   4
#define MAX_PIPES   256
#define MAX_TEX     1024    /* a power of two: the texture cache is open-addressed */
#define MAX_UPLOADS 64

/* shaders/ge.hlsl's cbuffer U, and its flag bits. */
typedef struct { uint32_t u0[4], u1[4]; int32_t dith[16]; uint32_t u2[4]; } frag_u;
enum {
    F_CLEAR = 1u << 0, F_TEX = 1u << 1, F_TFUNC = 2, F_TALPHA = 1u << 5, F_TDOUBLE = 1u << 6,
    F_CLAMPU = 1u << 7, F_CLAMPV = 1u << 8, F_ATEST = 1u << 9, F_FOG = 1u << 10, F_DITHER = 1u << 11,
    F_ZRANGE = 1u << 12, F_PREMUL = 1u << 13, F_SRC = 14, F_QUANT = 1u << 18, F_DNEG = 1u << 19,
    F_REST = 1u << 20
};

typedef struct { uint32_t addr, stride; int fmt; SDL_GPUTexture *tex; int dirty; } target;
typedef struct { uint32_t addr; SDL_GPUTexture *tex; int fresh; } zbuf;
typedef struct { uint32_t key; SDL_GPUGraphicsPipeline *p; } pipe;
typedef struct { uint64_t key, hash; uint32_t checked; SDL_GPUBuffer *buf; } texent;
typedef struct {
    int first, count, t, z;
    uint32_t pipe;
    frag_u u;
    SDL_GPUBuffer *tex;
    SDL_Rect sc;
    SDL_FColor bc;
} draw_rec;
/* Data for the next flush's copy pass: decoded texels to a buffer, or a VRAM
 * snapshot to a render target. */
typedef struct { void *data; uint32_t size; SDL_GPUBuffer *buf; SDL_GPUTexture *tex; } upload;

static SDL_GPUDevice *g_dev;
static SDL_GPUShader *g_vs, *g_ps;
static SDL_GPUTextureFormat g_zfmt;
static SDL_GPUBuffer *g_vbuf, *g_dummy;
static target g_t[MAX_TARGETS];
static int g_nt, g_cur = -1;
static zbuf g_z[MAX_ZBUFS];
static int g_nz;
static pipe g_pipes[MAX_PIPES];
static int g_npipes;
static texent g_tex[MAX_TEX];
static int g_ntex;
static bpr_vert *g_v;
static int g_nv;
static draw_rec *g_d;
static int g_nd;
static upload g_up[MAX_UPLOADS];
static int g_nup;
static uint32_t g_frame;
static void *g_picture;                /* SDL_SetAtomicPointer / SDL_GetAtomicPointer */
static int g_check;
static uint64_t g_skipped, g_inexact, g_untextured;

SDL_GPUTexture *bpr_backend_picture(void) { return (SDL_GPUTexture *)SDL_GetAtomicPointer(&g_picture); }

static void flush(void);

/* ---- render targets ------------------------------------------------------ */

static SDL_GPUTexture *make_texture(SDL_GPUTextureFormat fmt, SDL_GPUTextureUsageFlags usage) {
    const SDL_GPUTextureCreateInfo ti = { .type = SDL_GPU_TEXTURETYPE_2D, .format = fmt, .usage = usage,
                                          .width = TW, .height = TH, .layer_count_or_depth = 1, .num_levels = 1 };
    return SDL_CreateGPUTexture(g_dev, &ti);
}

static int find_target(uint32_t addr) {
    for (int i = 0; i < g_nt; i++)
        if (g_t[i].addr == addr) return i;
    return -1;
}

static int zbuf_for(uint32_t addr) {
    for (int i = 0; i < g_nz; i++)
        if (g_z[i].addr == addr) return i;
    if (g_nz == MAX_ZBUFS) return 0;
    SDL_GPUTexture *t = make_texture(g_zfmt, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
    if (!t) return g_nz ? 0 : -1;
    g_z[g_nz] = (zbuf){ addr, t, 1 };
    return g_nz++;
}

static void queue_upload(void *data, uint32_t size, SDL_GPUBuffer *buf, SDL_GPUTexture *tex) {
    if (g_nup == MAX_UPLOADS) flush();
    g_up[g_nup++] = (upload){ data, size, buf, tex };
}

/* Guest VRAM as it is now, into the target: before the GPU draws into a
 * buffer for the first time, and after the CPU wrote it. */
static void snapshot(target *t) {
    /* Uploads go before a flush's draws: queued draws into t would land on top of the snapshot. */
    for (int i = 0; i < g_nd; i++)
        if (&g_t[g_d[i].t] == t) { flush(); break; }
    uint32_t *px = malloc((size_t)TW * TH * 4);
    if (!px) return;
    const uint32_t bytes = t->fmt == 3 ? 4u : 2u;
    for (uint32_t y = 0; y < TH; y++) {
        const uint8_t *row = psp_mem_ptr(t->addr + y * t->stride * bytes, t->stride * bytes);
        for (uint32_t x = 0; x < TW; x++) {
            uint32_t c = 0;
            if (row && x < t->stride)
                c = bytes == 4 ? (uint32_t)row[x * 4] | (uint32_t)row[x * 4 + 1] << 8 |
                                 (uint32_t)row[x * 4 + 2] << 16 | (uint32_t)row[x * 4 + 3] << 24
                               : psp_color_expand((uint32_t)row[x * 2] | (uint32_t)row[x * 2 + 1] << 8, t->fmt);
            px[y * TW + x] = c;
        }
    }
    t->dirty = 0;
    queue_upload(px, TW * TH * 4, NULL, t->tex);
}

/* ---- textures ------------------------------------------------------------ */

static uint64_t hash_bytes(uint64_t h, const uint8_t *p, size_t n) {
    for (; n >= 8; n -= 8, p += 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = (h ^ w) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    while (n--) h = (h ^ *p++) * 0x100000001B3ull;
    return h;
}

/* The bytes the texture reads, for its content hash. */
static uint32_t tex_bytes(const psp_draw_state *st) {
    static const int BPP[11] = { 16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8 };
    if (st->tex_fmt >= PSP_TPSM_DXT1)
        return (uint32_t)(st->tex_bw / 4) * (uint32_t)((st->tex_h + 3) / 4) * (st->tex_fmt == PSP_TPSM_DXT1 ? 8u : 16u);
    const uint32_t rowb = (uint32_t)st->tex_bw * (uint32_t)BPP[st->tex_fmt] / 8;
    const uint32_t rows = st->tex_swizzle ? (uint32_t)(st->tex_h + 7) & ~7u : (uint32_t)st->tex_h;
    const uint32_t need = (uint32_t)(st->tex_h - 1) * rowb + (uint32_t)st->tex_w * (uint32_t)BPP[st->tex_fmt] / 8;
    return rows * rowb > need ? rows * rowb : need;
}

/* The texture decoded through psp_tex_fetch, the shared decoder, into a GPU
 * buffer, one per address, format, size and palette; decoded again when its
 * bytes change, checked once a frame. May flush, so call it before writing a
 * primitive's vertices. */
static SDL_GPUBuffer *texture(const psp_draw_state *st) {
    if (st->tex_fmt > PSP_TPSM_DXT5 || st->tex_w <= 0 || st->tex_h <= 0 || st->tex_bw <= 0 ||
        st->tex_w > 1024 || st->tex_h > 1024) return NULL;
    const int indexed = st->tex_fmt >= PSP_TPSM_T4 && st->tex_fmt <= PSP_TPSM_T32;
    const uint32_t id[7] = {
        st->tex_addr, (uint32_t)st->tex_fmt, (uint32_t)st->tex_w, (uint32_t)st->tex_h, (uint32_t)st->tex_bw,
        (uint32_t)st->tex_swizzle,
        indexed ? (uint32_t)(st->clut_fmt | st->clut_shift << 2 | st->clut_mask << 8 | st->clut_start << 16) : 0u };
    uint64_t key = hash_bytes(0xCBF29CE484222325ull, (const uint8_t *)id, sizeof id);
    /* The palette is part of the key: one texture drawn with two CLUTs in a
     * frame is two decodes. */
    if (indexed && st->clut) key = hash_bytes(key, st->clut, 1024);
    uint32_t i = (uint32_t)key & (MAX_TEX - 1);
    while (g_tex[i].buf && g_tex[i].key != key) i = (i + 1) & (MAX_TEX - 1);   /* at most half full: ends */
    if (!g_tex[i].buf && g_ntex == MAX_TEX / 2) {
        /* shortcut: half full (palette fades add an entry a frame) drops every texture; evict by age if that shows */
        flush();                        /* queued draws and uploads name these buffers */
        for (int k = 0; k < MAX_TEX; k++)
            if (g_tex[k].buf) SDL_ReleaseGPUBuffer(g_dev, g_tex[k].buf);
        memset(g_tex, 0, sizeof g_tex);
        g_ntex = 0;
        i = (uint32_t)key & (MAX_TEX - 1);
    }
    texent *e = &g_tex[i];
    if (e->buf && e->checked == g_frame) return e->buf;
    const uint32_t n = tex_bytes(st);
    const uint8_t *src = psp_mem_ptr(st->tex_addr, n);
    const uint64_t h = hash_bytes(0x84222325CBF29CE4ull, src ? src : (const uint8_t *)"", src ? n : 0);
    if (e->buf && e->hash == h) { e->checked = g_frame; return e->buf; }
    const uint32_t size = (uint32_t)st->tex_w * (uint32_t)st->tex_h * 4;
    if (!e->buf) {
        const SDL_GPUBufferCreateInfo bi = { .usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, .size = size };
        e->buf = SDL_CreateGPUBuffer(g_dev, &bi);
        if (!e->buf) return NULL;
        e->key = key;
        g_ntex++;
    }
    uint32_t *px = malloc(size);
    if (!px) return NULL;
    for (int y = 0; y < st->tex_h; y++)
        for (int x = 0; x < st->tex_w; x++) px[y * st->tex_w + x] = psp_tex_fetch(st, x, y);
    e->hash = h;
    e->checked = g_frame;
    queue_upload(px, size, e->buf, NULL);
    return e->buf;
}

/* ---- pipelines ----------------------------------------------------------- */

/* Key: blend on (bit 0), source factor (1-4), destination factor (5-8), op
 * (9-11), colour write mask (12-15), depth test (16), compare (17-20), depth
 * write (21). SDL's enums fit those widths. */
static SDL_GPUGraphicsPipeline *pipeline(uint32_t key) {
    for (int i = 0; i < g_npipes; i++)
        if (g_pipes[i].key == key) return g_pipes[i].p;
    if (g_npipes == MAX_PIPES) return NULL;
    const SDL_GPUVertexBufferDescription vb = { .slot = 0, .pitch = sizeof(bpr_vert),
                                                .input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX };
    const SDL_GPUVertexAttribute va[3] = {
        { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 0 },
        { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 16 },
        { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 32 },
    };
    const SDL_GPUColorTargetDescription ct = {
        .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .blend_state = {
            .src_color_blendfactor = (SDL_GPUBlendFactor)((key >> 1) & 15),
            .dst_color_blendfactor = (SDL_GPUBlendFactor)((key >> 5) & 15),
            .color_blend_op = (SDL_GPUBlendOp)((key >> 9) & 7),
            .src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE,
            .dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO,
            .alpha_blend_op = SDL_GPU_BLENDOP_ADD,
            .color_write_mask = (SDL_GPUColorComponentFlags)((key >> 12) & 15),
            .enable_blend = (key & 1) != 0,
            .enable_color_write_mask = true,
        },
    };
    const SDL_GPUGraphicsPipelineCreateInfo pi = {
        .vertex_shader = g_vs,
        .fragment_shader = g_ps,
        .vertex_input_state = { .vertex_buffer_descriptions = &vb, .num_vertex_buffers = 1,
                                .vertex_attributes = va, .num_vertex_attributes = 3 },
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        /* No depth clip: the GE clamps depth to 0..65535 instead. */
        .rasterizer_state = { .fill_mode = SDL_GPU_FILLMODE_FILL, .cull_mode = SDL_GPU_CULLMODE_NONE,
                              .front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE, .enable_depth_clip = false },
        .depth_stencil_state = { .compare_op = (SDL_GPUCompareOp)((key >> 17) & 15),
                                 .enable_depth_test = (key >> 16) & 1, .enable_depth_write = (key >> 21) & 1 },
        .target_info = { .color_target_descriptions = &ct, .num_color_targets = 1,
                         .depth_stencil_format = g_zfmt, .has_depth_stencil_target = true },
    };
    SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(g_dev, &pi);
    if (!p) { SDL_Log("bpr: pipeline 0x%06X: %s", key, SDL_GetError()); return NULL; }
    g_pipes[g_npipes++] = (pipe){ key, p };
    return p;
}

/* A fixed blend colour as a factor: plain ONE and ZERO when it is white or
 * black, else the blend constant. Returns 0 if the constant is already taken
 * by a different colour. */
static int fixed_factor(uint32_t fix, SDL_GPUBlendFactor *f, SDL_FColor *bc, int *bc_set) {
    fix &= 0xFFFFFF;
    if (fix == 0xFFFFFF) { *f = SDL_GPU_BLENDFACTOR_ONE; return 1; }
    if (fix == 0) { *f = SDL_GPU_BLENDFACTOR_ZERO; return 1; }
    const SDL_FColor c = { (float)(fix & 0xFF) / 255.0f, (float)((fix >> 8) & 0xFF) / 255.0f,
                           (float)((fix >> 16) & 0xFF) / 255.0f, 1.0f };
    *f = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
    if (*bc_set && (bc->r != c.r || bc->g != c.g || bc->b != c.b)) return 0;
    *bc = c;
    *bc_set = 1;
    return 1;
}

/* A GE blend factor (ALPHA's A or B field) as a GPU one. Codes 0 and 1 name
 * the other colour: the destination for a source factor, the source for a
 * destination factor. The doubled alphas (6-9) have no GPU factor: the
 * plain one stands in, and the caller counts it. */
static SDL_GPUBlendFactor ge_factor(int code, int is_src) {
    switch (code) {
    case 0:  return is_src ? SDL_GPU_BLENDFACTOR_DST_COLOR : SDL_GPU_BLENDFACTOR_SRC_COLOR;
    case 1:  return is_src ? SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR : SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
    case 2: case 6: return SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    case 3: case 7: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    case 4: case 8: return SDL_GPU_BLENDFACTOR_DST_ALPHA;
    default: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
    }
}

static const SDL_GPUCompareOp ZFUNC[8] = {
    SDL_GPU_COMPAREOP_NEVER, SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_EQUAL, SDL_GPU_COMPAREOP_NOT_EQUAL,
    SDL_GPU_COMPAREOP_LESS, SDL_GPU_COMPAREOP_LESS_OR_EQUAL, SDL_GPU_COMPAREOP_GREATER,
    SDL_GPU_COMPAREOP_GREATER_OR_EQUAL,
};

/* ---- drawing ------------------------------------------------------------- */

/* The n vertices just written at g_v + g_nv, as a draw with proto's state: joined
 * to the last draw when that has the same, or followed by a second pass with
 * pipeline `rest` (not 0). */
static void push(const draw_rec *proto, uint32_t rest, int n) {
    if (!n) return;
    draw_rec d = *proto;
    d.first = g_nv;
    d.count = n;
    g_nv += n;
    if (rest) {
        draw_rec r = d;
        r.u.u0[0] |= F_REST;
        r.pipe = rest;
        g_d[g_nd++] = d;
        g_d[g_nd++] = r;
        return;
    }
    draw_rec *p = g_nd ? &g_d[g_nd - 1] : NULL;
    if (p && p->first + p->count == d.first && p->t == d.t && p->z == d.z && p->pipe == d.pipe &&
        p->tex == d.tex && !memcmp(&p->u, &d.u, sizeof d.u) && !memcmp(&p->sc, &d.sc, sizeof d.sc) &&
        !memcmp(&p->bc, &d.bc, sizeof d.bc)) {
        p->count += n;                  /* same state: one draw */
        return;
    }
    g_d[g_nd++] = d;
}

static void gpu_draw(int prim, const psp_vertex *v, int count, const psp_draw_state *st) {
    if (g_cur < 0 || count <= 0) return;
    const int lines = prim == PSP_PRIM_POINTS || prim == PSP_PRIM_LINES || prim == PSP_PRIM_LINE_STRIP;
    const int room = lines ? BPR_LINE_MAX : BPR_TRIS_MAX(count);
    if (room > MAX_VERTS) { g_skipped++; g_t[g_cur].dirty = 1; return; }   /* VRAM, which has it, replaces the target */
    const int x0 = st->sc_x0 < 0 ? 0 : st->sc_x0, y0 = st->sc_y0 < 0 ? 0 : st->sc_y0;
    const int x1 = st->sc_x1 > 479 ? 479 : st->sc_x1, y1 = st->sc_y1 > 271 ? 271 : st->sc_y1;
    if (x1 < x0 || y1 < y0) return;
    if (g_nv + room > MAX_VERTS || g_nd + 2 > MAX_DRAWS) flush();

    /* What may flush comes first, before this primitive's vertices go in. */
    target *t = &g_t[g_cur];
    if (t->dirty) snapshot(t);          /* before the software draws this primitive into VRAM */
    SDL_GPUBuffer *tex = NULL;
    if (st->tex_enable && !st->clear) {
        tex = texture(st);
        if (!tex) g_untextured++;
    }
    const int have_z = st->zaddr && st->zbw > 0;
    const int z = zbuf_for(have_z ? st->zaddr : 0);
    if (z < 0) return;

    draw_rec d = { .t = g_cur, .z = z, .tex = tex,
                   .sc = { x0, y0, x1 - x0 + 1, y1 - y0 + 1 }, .bc = { 1, 1, 1, 1 } };
    uint32_t fl = 0, key;
    const int blend = st->blend && !st->clear;
    if (st->clear) {
        fl |= F_CLEAR;
        const uint32_t mask = (st->clear_color ? 7u : 0u) | (st->clear_alpha ? 8u : 0u);
        key = mask << 12 | 1u << 16 | (uint32_t)SDL_GPU_COMPAREOP_ALWAYS << 17 |
              (uint32_t)(st->clear_depth && have_z) << 21;
    } else {
        key = 7u << 12;                 /* the alpha byte is the stencil's: draws leave it */
        if (st->ztest && have_z)
            key |= 1u << 16 | (uint32_t)ZFUNC[st->zfunc & 7] << 17 | (uint32_t)(st->zwrite != 0) << 21;
        if (tex) {
            fl |= F_TEX | (uint32_t)(st->tex_func & 7) << F_TFUNC;
            if (st->tex_alpha) fl |= F_TALPHA;
            if (st->tex_double) fl |= F_TDOUBLE;
            if (st->tex_clamp_u) fl |= F_CLAMPU;
            if (st->tex_clamp_v) fl |= F_CLAMPV;
        }
        if (st->atest) fl |= F_ATEST;
        if (st->fog && st->xf) fl |= F_FOG;
        if (blend) {
            static const SDL_GPUBlendOp OP[5] = { SDL_GPU_BLENDOP_ADD, SDL_GPU_BLENDOP_SUBTRACT,
                                                  SDL_GPU_BLENDOP_REVERSE_SUBTRACT, SDL_GPU_BLENDOP_MIN,
                                                  SDL_GPU_BLENDOP_MAX };
            const int s = st->blend_src, dc = st->blend_dst, op = st->blend_op;
            int exact = op < 5 && !(dc >= 6 && dc <= 9);
            SDL_GPUBlendFactor sf, df;
            int bc_set = 0;
            /* A source factor that needs no destination is applied in the
             * shader with the software's rounding, unless the destination
             * factor reads the source colour. */
            const int src_needs_dst = s == 0 || s == 1 || s == 4 || s == 5 || s == 8 || s == 9;
            if (!src_needs_dst && dc != 0 && dc != 1 && op <= 2) {
                fl |= F_PREMUL | (uint32_t)(s > 10 ? 10 : s) << F_SRC;
                sf = SDL_GPU_BLENDFACTOR_ONE;
            } else if (s >= 10) {
                exact &= fixed_factor(st->blend_sfix, &sf, &d.bc, &bc_set);
            } else {
                sf = ge_factor(s, 1);
                exact &= !(s >= 6 && s <= 9);
            }
            if (dc >= 10) exact &= fixed_factor(st->blend_dfix, &df, &d.bc, &bc_set);
            else df = ge_factor(dc, 0);
            if (!exact) g_inexact++;
            key |= 1u | (uint32_t)sf << 1 | (uint32_t)df << 5 | (uint32_t)OP[op < 5 ? op : 4] << 9;
        }
    }
    /* Dither is added after the blend. With the source term made in the
     * shader and an add or subtract, adding it to that term is the same sum
     * (reverse subtract takes it negated; a term below 0 gets a second pass,
     * below). Other blends go without. */
    if (st->dither && (!blend || (fl & F_PREMUL))) fl |= F_DITHER | (blend && st->blend_op == 2 ? F_DNEG : 0u);
    if (st->xf) fl |= F_ZRANGE;
    if (t->fmt != 3 && !blend) fl |= F_QUANT;
    d.pipe = key;
    d.u.u0[0] = fl;
    d.u.u0[1] = st->tex_env;
    d.u.u0[2] = st->fog_color;
    d.u.u0[3] = (uint32_t)t->fmt;
    d.u.u1[0] = (uint32_t)st->tex_w;
    d.u.u1[1] = (uint32_t)st->tex_h;
    d.u.u1[2] = (uint32_t)(st->atest_func & 7) | (uint32_t)(st->atest_ref & 0xFF) << 8 |
                (uint32_t)(st->atest_mask & 0xFF) << 16;
    d.u.u1[3] = st->blend_sfix;
    for (int i = 0; i < 16; i++) d.u.dith[i] = st->dither_matrix[i];
    d.u.u2[0] = (uint32_t)st->minz;
    d.u.u2[1] = (uint32_t)st->maxz;

    /* A dithered source term below 0 would take the destination down with
     * it; a colour target can't hold that, so a second pass over the same
     * triangles takes off what the first one dropped. */
    uint32_t rest = 0;
    if ((fl & F_DITHER) && blend && (st->blend_op == 0 || st->blend_op == 2)) {
        uint32_t zk = key & (1u << 16 | 15u << 17);
        if ((key >> 21) & 1) zk = 1u << 16 | (uint32_t)SDL_GPU_COMPAREOP_EQUAL << 17;   /* the first pass's own depth */
        rest = 1u | (uint32_t)SDL_GPU_BLENDFACTOR_ONE << 1 | (uint32_t)SDL_GPU_BLENDFACTOR_ONE << 5 |
               (uint32_t)(st->blend_op == 0 ? SDL_GPU_BLENDOP_REVERSE_SUBTRACT : SDL_GPU_BLENDOP_ADD) << 9 |
               7u << 12 | zk;
    }
    if (!lines) {
        int skipped = 0;
        push(&d, rest, bpr_triangles(prim, v, count, st, TW, TH, g_v + g_nv, &skipped));
        return;
    }
    const int pts = prim == PSP_PRIM_POINTS;
    for (int i = 0; pts ? i < count : i + 1 < count; i += prim == PSP_PRIM_LINES ? 2 : 1) {
        if (g_nv + BPR_LINE_MAX > MAX_VERTS || g_nd + 2 > MAX_DRAWS) flush();
        push(&d, rest, bpr_line(&v[i], pts ? NULL : &v[i + 1], st, TW, TH, g_v + g_nv));
    }
}

/* Uploads, then the draws in order, one render pass per run of draws into
 * the same target and depth buffer. */
static void flush(void) {
    if (!g_nd && !g_nup) return;
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) { SDL_Log("bpr: no command buffer: %s", SDL_GetError()); goto done; }
    const uint32_t vbytes = (uint32_t)g_nv * sizeof(bpr_vert);
    uint32_t total = vbytes;
    for (int i = 0; i < g_nup; i++) total += g_up[i].size;
    if (total) {
        const SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = total };
        SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(g_dev, &ti);
        uint8_t *p = tb ? SDL_MapGPUTransferBuffer(g_dev, tb, false) : NULL;
        if (p) {
            memcpy(p, g_v, vbytes);
            uint32_t off = vbytes;
            for (int i = 0; i < g_nup; i++) { memcpy(p + off, g_up[i].data, g_up[i].size); off += g_up[i].size; }
            SDL_UnmapGPUTransferBuffer(g_dev, tb);
            SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
            if (vbytes) {
                const SDL_GPUTransferBufferLocation from = { tb, 0 };
                const SDL_GPUBufferRegion to = { g_vbuf, 0, vbytes };
                SDL_UploadToGPUBuffer(copy, &from, &to, true);
            }
            off = vbytes;
            for (int i = 0; i < g_nup; i++) {
                if (g_up[i].buf) {
                    const SDL_GPUTransferBufferLocation from = { tb, off };
                    const SDL_GPUBufferRegion to = { g_up[i].buf, 0, g_up[i].size };
                    SDL_UploadToGPUBuffer(copy, &from, &to, true);
                } else {
                    const SDL_GPUTextureTransferInfo from = { .transfer_buffer = tb, .offset = off,
                                                              .pixels_per_row = TW, .rows_per_layer = TH };
                    const SDL_GPUTextureRegion to = { .texture = g_up[i].tex, .w = TW, .h = TH, .d = 1 };
                    /* No cycling: the window thread blits this texture, and cycling swaps it underneath. */
                    SDL_UploadToGPUTexture(copy, &from, &to, false);
                }
                off += g_up[i].size;
            }
            SDL_EndGPUCopyPass(copy);
        } else {
            SDL_Log("bpr: no transfer buffer: %s", SDL_GetError());
        }
        if (tb) SDL_ReleaseGPUTransferBuffer(g_dev, tb);
    }
    for (int i = 0; i < g_nd; ) {
        const int t = g_d[i].t, z = g_d[i].z;
        const SDL_GPUColorTargetInfo ci = { .texture = g_t[t].tex, .load_op = SDL_GPU_LOADOP_LOAD,
                                            .store_op = SDL_GPU_STOREOP_STORE };
        const SDL_GPUDepthStencilTargetInfo di = {
            .texture = g_z[z].tex, .clear_depth = 0.0f,
            .load_op = g_z[z].fresh ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD, .store_op = SDL_GPU_STOREOP_STORE,
            .stencil_load_op = SDL_GPU_LOADOP_DONT_CARE, .stencil_store_op = SDL_GPU_STOREOP_DONT_CARE };
        g_z[z].fresh = 0;
        SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &ci, 1, &di);
        const SDL_GPUBufferBinding vb = { g_vbuf, 0 };
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        uint32_t bound = ~0u;
        for (; i < g_nd && g_d[i].t == t && g_d[i].z == z; i++) {
            const draw_rec *d = &g_d[i];
            if (d->pipe != bound) {
                SDL_GPUGraphicsPipeline *p = pipeline(d->pipe);
                if (!p) continue;
                SDL_BindGPUGraphicsPipeline(pass, p);
                bound = d->pipe;
            }
            SDL_SetGPUScissor(pass, &d->sc);
            SDL_SetGPUBlendConstants(pass, d->bc);
            SDL_PushGPUFragmentUniformData(cmd, 0, &d->u, sizeof d->u);
            SDL_GPUBuffer *tex = d->tex ? d->tex : g_dummy;
            SDL_BindGPUFragmentStorageBuffers(pass, 0, &tex, 1);
            SDL_DrawGPUPrimitives(pass, (Uint32)d->count, 1, (Uint32)d->first, 0);
        }
        SDL_EndGPURenderPass(pass);
    }
    SDL_SubmitGPUCommandBuffer(cmd);
done:
    for (int i = 0; i < g_nup; i++) free(g_up[i].data);
    g_nup = g_nv = g_nd = 0;
}

/* ---- the check against the software picture ------------------------------ */

static void write_ppm(const char *path, const uint32_t *px) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n480 272\n255\n");
    for (int i = 0; i < 480 * 272; i++) {
        fputc((int)(px[i] & 0xFF), f);
        fputc((int)((px[i] >> 8) & 0xFF), f);
        fputc((int)((px[i] >> 16) & 0xFF), f);
    }
    fclose(f);
}

/* A colour as a framebuffer of format `fmt` keeps it. */
static uint32_t as_stored(uint32_t c, int fmt) {
    const uint32_t r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
    switch (fmt) {
    case 0:  return psp_color_expand(r >> 3 | (g >> 2) << 5 | (b >> 3) << 11, 0);
    case 1:  return psp_color_expand(r >> 3 | (g >> 3) << 5 | (b >> 3) << 10, 1);
    case 2:  return psp_color_expand(r >> 4 | (g >> 4) << 4 | (b >> 4) << 8, 2);
    default: return c;
    }
}

/* The GPU's frame against guest VRAM, which the software drew: the mean
 * absolute difference per channel, and the share of pixels off by more than 8
 * in any channel. BPR_CHECK_DIR=<folder> saves the first 20 frames that
 * differ (mean above BPR_CHECK_MIN, default 1; from frame BPR_CHECK_FROM on)
 * as PPM pairs. */
static void check(const target *t) {
    static double sum, worst;
    static uint32_t frames, worst_frame, dumps;
    static uint32_t sw[480 * 272], gq[480 * 272];
    const SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = TW * TH * 4 };
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(g_dev, &ti);
    SDL_GPUCommandBuffer *cmd = tb ? SDL_AcquireGPUCommandBuffer(g_dev) : NULL;
    if (!cmd) { if (tb) SDL_ReleaseGPUTransferBuffer(g_dev, tb); return; }
    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
    const SDL_GPUTextureRegion from = { .texture = t->tex, .w = TW, .h = TH, .d = 1 };
    const SDL_GPUTextureTransferInfo to = { .transfer_buffer = tb, .pixels_per_row = TW, .rows_per_layer = TH };
    SDL_DownloadFromGPUTexture(copy, &from, &to);
    SDL_EndGPUCopyPass(copy);
    SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (fence) { SDL_WaitForGPUFences(g_dev, true, &fence, 1); SDL_ReleaseGPUFence(g_dev, fence); }
    const uint32_t *gpu = SDL_MapGPUTransferBuffer(g_dev, tb, false);
    if (!gpu) { SDL_ReleaseGPUTransferBuffer(g_dev, tb); return; }
    uint64_t ad = 0, off = 0;
    const uint32_t bytes = t->fmt == 3 ? 4u : 2u;
    for (int y = 0; y < 272; y++) {
        const uint8_t *row = psp_mem_ptr(t->addr + (uint32_t)y * t->stride * bytes, 480 * bytes);
        for (int x = 0; x < 480; x++) {
            uint32_t s = 0;
            if (row) s = bytes == 4 ? (uint32_t)row[x * 4] | (uint32_t)row[x * 4 + 1] << 8 | (uint32_t)row[x * 4 + 2] << 16
                                    : psp_color_expand((uint32_t)row[x * 2] | (uint32_t)row[x * 2 + 1] << 8, t->fmt);
            const uint32_t g = as_stored(gpu[y * TW + x], t->fmt);
            int m = 0;
            for (int c = 0; c < 24; c += 8) {
                const int dlt = abs((int)((s >> c) & 0xFF) - (int)((g >> c) & 0xFF));
                ad += (uint64_t)dlt;
                if (dlt > m) m = dlt;
            }
            off += m > 8;
            sw[y * 480 + x] = s;
            gq[y * 480 + x] = g;
        }
    }
    SDL_UnmapGPUTransferBuffer(g_dev, tb);
    SDL_ReleaseGPUTransferBuffer(g_dev, tb);
    const double mad = (double)ad / (480.0 * 272.0 * 3.0);
    sum += mad;
    frames++;
    if (mad > worst) { worst = mad; worst_frame = g_frame; }
    const char *dir = SDL_getenv("BPR_CHECK_DIR"), *min = SDL_getenv("BPR_CHECK_MIN");
    const char *first = SDL_getenv("BPR_CHECK_FROM");
    if (dir && mad > (min ? SDL_atof(min) : 1.0) && g_frame >= (first ? (uint32_t)SDL_atoi(first) : 0u) && dumps < 20) {
        char path[512];
        snprintf(path, sizeof path, "%s/f%06u_gpu.ppm", dir, g_frame);
        write_ppm(path, gq);
        snprintf(path, sizeof path, "%s/f%06u_sw.ppm", dir, g_frame);
        write_ppm(path, sw);
        dumps++;
    }
    if (frames % 120 == 0 || mad > 4.0)
        fprintf(stderr, "bpr check: frame %u mad %.3f (%.2f%% of pixels off by >8); %u frames mean %.3f, "
                "worst %.3f at %u\n", g_frame, mad, 100.0 * (double)off / (480.0 * 272.0), frames,
                sum / frames, worst, worst_frame);
}

/* ---- the backend --------------------------------------------------------- */

static int bpr_init(int width, int height) {
    if (g_dev) return 0;
    SDL_GPUDevice *dev = bpr_platform_device();
    if (!dev) {     /* headless: a device of its own, no window */
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) SDL_Log("bpr: SDL video: %s", SDL_GetError());
        dev = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_DXIL | SDL_GPU_SHADERFORMAT_SPIRV, false, NULL);
        if (!dev) { SDL_Log("bpr: no GPU device: %s", SDL_GetError()); return -1; }
    }
    const SDL_GPUShaderFormat have = SDL_GetGPUShaderFormats(dev);
    const int dxil = (have & SDL_GPU_SHADERFORMAT_DXIL) != 0;
    if (!dxil && !(have & SDL_GPU_SHADERFORMAT_SPIRV)) { SDL_Log("bpr: the GPU takes neither DXIL nor SPIR-V"); return -1; }
    g_dev = dev;
    const SDL_GPUShaderCreateInfo vs = {
        .code_size = dxil ? sizeof ge_vs_dxil : sizeof ge_vs_spirv, .code = dxil ? ge_vs_dxil : ge_vs_spirv,
        .entrypoint = "vs_main", .format = dxil ? SDL_GPU_SHADERFORMAT_DXIL : SDL_GPU_SHADERFORMAT_SPIRV,
        .stage = SDL_GPU_SHADERSTAGE_VERTEX };
    const SDL_GPUShaderCreateInfo ps = {
        .code_size = dxil ? sizeof ge_ps_dxil : sizeof ge_ps_spirv, .code = dxil ? ge_ps_dxil : ge_ps_spirv,
        .entrypoint = "ps_main", .format = vs.format, .stage = SDL_GPU_SHADERSTAGE_FRAGMENT,
        .num_storage_buffers = 1, .num_uniform_buffers = 1 };
    g_vs = SDL_CreateGPUShader(g_dev, &vs);
    g_ps = SDL_CreateGPUShader(g_dev, &ps);
    g_zfmt = SDL_GPUTextureSupportsFormat(g_dev, SDL_GPU_TEXTUREFORMAT_D16_UNORM, SDL_GPU_TEXTURETYPE_2D,
                                          SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)
                 ? SDL_GPU_TEXTUREFORMAT_D16_UNORM : SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    const SDL_GPUBufferCreateInfo vb = { .usage = SDL_GPU_BUFFERUSAGE_VERTEX, .size = MAX_VERTS * sizeof(bpr_vert) };
    const SDL_GPUBufferCreateInfo db = { .usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, .size = 16 };
    g_vbuf = SDL_CreateGPUBuffer(g_dev, &vb);
    g_dummy = SDL_CreateGPUBuffer(g_dev, &db);
    g_v = malloc(MAX_VERTS * sizeof(bpr_vert));
    g_d = malloc(MAX_DRAWS * sizeof(draw_rec));
    if (!g_vs || !g_ps || !g_vbuf || !g_dummy || !g_v || !g_d) {
        SDL_Log("bpr: init: %s", SDL_GetError());
        g_dev = NULL;   /* shortcut: what was made leaks; init fails at most once a run */
        return -1;
    }
    g_check = SDL_getenv("BPR_CHECK") != NULL;
    SDL_Log("bpr: GPU backend on %s%s", SDL_GetGPUDeviceDriver(g_dev), g_check ? ", checked against software" : "");
    return psp_render_software.init(width, height);
}

static void bpr_shutdown(void) { psp_render_software.shutdown(); }

static void bpr_set_target(uint32_t addr, uint32_t stride, int fmt) {
    psp_render_software.set_target(addr, stride, fmt);
    g_cur = -1;
    if (!addr || !stride || stride > TW) return;
    int i = find_target(addr);
    if (i < 0) {
        if (g_nt == MAX_TARGETS) return;
        SDL_GPUTexture *tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                           SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
        if (!tex) return;
        i = g_nt++;
        g_t[i] = (target){ addr, stride, fmt, tex, 1 };
    } else if (g_t[i].stride != stride || g_t[i].fmt != fmt) {
        g_t[i].stride = stride;
        g_t[i].fmt = fmt;
        g_t[i].dirty = 1;
    }
    g_cur = i;
}

static void bpr_draw(int prim, const psp_vertex *v, int count, const psp_draw_state *st) {
    gpu_draw(prim, v, count, st);       /* first: it may snapshot VRAM as it was before this primitive */
    psp_render_software.draw(prim, v, count, st);
}

static void bpr_finish(void) { psp_render_software.finish(); }

static void bpr_present(uint32_t addr, uint32_t stride, int fmt) {
    psp_render_software.present(addr, stride, fmt);
    const int i = find_target(addr & PSP_ADDR_MASK);    /* targets are at 0x04..., a game may show 0x44... */
    target *t = i >= 0 && g_t[i].stride == stride && g_t[i].fmt == fmt ? &g_t[i] : NULL;
    if (t && t->dirty) snapshot(t);     /* the CPU wrote it: a movie frame, say */
    flush();
    if (t && g_check) check(t);
    SDL_SetAtomicPointer(&g_picture, t ? t->tex : NULL);
    g_frame++;
}

/* A CPU write to a framebuffer the GPU draws into: the GPU's copy is out of
 * date, and VRAM, which the software keeps exact, replaces it before the next
 * GPU draw or present. Reads need nothing: VRAM is always exact. */
static void bpr_vram_access(uint32_t addr, uint32_t size, int write) {
    if (!write) return;
    addr &= PSP_ADDR_MASK;              /* the CPU writes VRAM through its uncached mirror too */
    for (int i = 0; i < g_nt; i++) {
        const uint32_t len = g_t[i].stride * TH * (g_t[i].fmt == 3 ? 4u : 2u);
        if (addr < g_t[i].addr + len && addr + size > g_t[i].addr) g_t[i].dirty = 1;
    }
}

void bpr_backend_report(void) {
    if (!g_dev) return;
    fprintf(stderr, "bpr: %d targets, %d pipelines; not drawn: %llu primitives (too many vertices), %llu textures; "
            "%llu blends approximated\n", g_nt, g_npipes, (unsigned long long)g_skipped,
            (unsigned long long)g_untextured, (unsigned long long)g_inexact);
}

const psp_render_backend bpr_backend = {
    "baiser", bpr_init, bpr_shutdown, bpr_set_target, bpr_draw, bpr_finish, bpr_present, bpr_vram_access
};
