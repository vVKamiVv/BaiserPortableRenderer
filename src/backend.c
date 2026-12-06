/* The GPU backend, at the PSP's resolution or a whole multiple of it. See include/bpr/bpr.h.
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
#include "texpack.h"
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
typedef struct { uint32_t u0[4], u1[4]; int32_t dith[16]; uint32_t u2[4]; float u3[4]; } frag_u;
enum {
    F_CLEAR = 1u << 0, F_TEX = 1u << 1, F_TFUNC = 2, F_TALPHA = 1u << 5, F_TDOUBLE = 1u << 6,
    F_CLAMPU = 1u << 7, F_CLAMPV = 1u << 8, F_ATEST = 1u << 9, F_FOG = 1u << 10, F_DITHER = 1u << 11,
    F_ZRANGE = 1u << 12, F_PREMUL = 1u << 13, F_SRC = 14, F_QUANT = 1u << 18, F_DNEG = 1u << 19,
    F_REST = 1u << 20, F_COPY = 1u << 21, F_NEAREST = 1u << 22, F_LINEAR = 1u << 23
};

/* tex: the picture, scale x the PSP's size; ms: what is drawn into with MSAA
 * (resolved into tex); snap: guest VRAM decoded, for snapshot(). */
typedef struct {
    uint32_t addr, stride;
    int fmt;
    SDL_GPUTexture *tex, *ms;
    SDL_GPUBuffer *snap;
    int dirty;
} target;
typedef struct { uint32_t addr; SDL_GPUTexture *tex; int fresh; } zbuf;
typedef struct { uint32_t key; SDL_GPUGraphicsPipeline *p; } pipe;
/* own: the decoded texture; buf: what draws read, own or a pack's image of
 * w x h texels, which u and v are scaled by sx, sy to reach; filter: the
 * pack's (0 the game's, 1 nearest, 2 linear). */
typedef struct {
    uint64_t key, hash;
    uint32_t checked;
    SDL_GPUBuffer *own, *buf;
    int w, h, filter;
    float sx, sy;
} texent;
/* A pack's image, loaded once, shared by every texture it stands for. */
typedef struct { char *file; SDL_GPUBuffer *buf; int w, h; } image;
typedef struct {
    int first, count, t, z;
    uint32_t pipe;
    frag_u u;
    SDL_GPUBuffer *tex;
    SDL_Rect sc;
    SDL_FColor bc;
} draw_rec;
/* Data for the next flush's copy pass: decoded texels or a VRAM snapshot, to a buffer. */
typedef struct { void *data; uint32_t size; SDL_GPUBuffer *buf; } upload;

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
static image *g_img;
static int g_nimg;
static char *g_pack_dir, *g_dump_dir;          /* bpr_backend_textures */
static int g_ntex;
static bpr_vert *g_v;
static int g_nv;
static draw_rec *g_d;
static int g_nd;
static upload g_up[MAX_UPLOADS];
static int g_nup;
static uint32_t g_frame;
static void *g_picture;                /* SDL_SetAtomicPointer / SDL_GetAtomicPointer */
static int g_scale = 1, g_msaa = 1, g_full;     /* bpr_backend_options */
static SDL_GPUSampleCount g_samples = SDL_GPU_SAMPLECOUNT_1;
static int g_check;
static uint64_t g_skipped, g_inexact, g_untextured;

SDL_GPUTexture *bpr_backend_picture(int *scale) {
    SDL_GPUTexture *t = (SDL_GPUTexture *)SDL_GetAtomicPointer(&g_picture);
    if (t && scale) *scale = g_scale;   /* after the load: init sets g_scale before the first picture */
    return t;
}

void bpr_backend_textures(const char *pack_dir, const char *dump_dir) {
    if (g_dev) return;
    SDL_free(g_pack_dir);
    SDL_free(g_dump_dir);
    g_pack_dir = pack_dir ? SDL_strdup(pack_dir) : NULL;
    g_dump_dir = dump_dir ? SDL_strdup(dump_dir) : NULL;
    if (g_dump_dir) SDL_CreateDirectory(g_dump_dir);
}

void bpr_backend_options(int scale, int msaa, int full_colour) {
    if (g_dev) return;                  /* targets are made at init's size */
    g_scale = scale < 0 ? 1 : scale > 8 ? 8 : scale;     /* 0: the display's, at init */
    g_msaa = msaa >= 8 ? 8 : msaa >= 4 ? 4 : msaa >= 2 ? 2 : 1;
    g_full = full_colour != 0;
}

static void flush(void);

/* ---- render targets ------------------------------------------------------ */

static SDL_GPUTexture *make_texture(SDL_GPUTextureFormat fmt, SDL_GPUTextureUsageFlags usage, SDL_GPUSampleCount n) {
    const SDL_GPUTextureCreateInfo ti = { .type = SDL_GPU_TEXTURETYPE_2D, .format = fmt, .usage = usage,
                                          .width = TW * g_scale, .height = TH * g_scale,
                                          .layer_count_or_depth = 1, .num_levels = 1, .sample_count = n };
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
    SDL_GPUTexture *t = make_texture(g_zfmt, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, g_samples);
    if (!t) return g_nz ? 0 : -1;
    g_z[g_nz] = (zbuf){ addr, t, 1 };
    return g_nz++;
}

static void queue_upload(void *data, uint32_t size, SDL_GPUBuffer *buf) {
    if (g_nup == MAX_UPLOADS) flush();
    g_up[g_nup++] = (upload){ data, size, buf };
}

static void push(const draw_rec *proto, uint32_t rest, int n);

/* Guest VRAM as it is now, drawn over the whole target (scaled, nearest):
 * before the GPU draws into a buffer for the first time, and after the CPU
 * wrote it. A draw rather than a copy, so it scales and lands in an MSAA
 * target too. z: any depth buffer (not tested); the next draw's keeps them in one pass. */
static void snapshot(target *t, int z) {
    if (z < 0) return;
    /* t->snap is uploaded before a flush's draws: one queued snapshot of t at a time. */
    for (int i = 0; i < g_nd; i++)
        if (&g_t[g_d[i].t] == t) { flush(); break; }
    if (g_nv + 6 > MAX_VERTS || g_nd + 1 > MAX_DRAWS) flush();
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
    queue_upload(px, TW * TH * 4, t->snap);
    psp_vertex c[2];
    memset(c, 0, sizeof c);
    c[1].x = TW * 16;
    c[1].y = TH * 16;
    c[1].u = TW;
    c[1].v = TH;
    psp_draw_state st;
    memset(&st, 0, sizeof st);
    int skipped = 0;
    draw_rec d = { .t = (int)(t - g_t), .z = z, .tex = t->snap, .sc = { 0, 0, TW * g_scale, TH * g_scale },
                   .bc = { 1, 1, 1, 1 }, .pipe = 15u << 12 };    /* no blend or depth test; writes alpha */
    d.u.u0[0] = F_COPY | F_CLAMPU | F_CLAMPV;
    d.u.u1[0] = TW;
    d.u.u1[1] = TH;
    push(&d, 0, bpr_triangles(PSP_PRIM_SPRITES, c, 2, &st, TW, TH, g_v + g_nv, &skipped));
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

/* A pack's image as a GPU buffer of 0xAABBGGRR texels, loaded on first use. */
static const image *pack_image(const char *file) {
    for (int i = 0; i < g_nimg; i++)
        if (strcmp(g_img[i].file, file) == 0) return g_img[i].buf ? &g_img[i] : NULL;
    char *name = SDL_strdup(file);
    image *im = name ? realloc(g_img, (size_t)(g_nimg + 1) * sizeof *g_img) : NULL;
    if (!im) { SDL_free(name); return NULL; }
    g_img = im;
    im = &g_img[g_nimg++];
    *im = (image){ name, NULL, 0, 0 };
    char path[1024];
    SDL_snprintf(path, sizeof path, "%s/%s", g_pack_dir, file);
    SDL_Surface *s = SDL_LoadPNG(path);     /* shortcut: PNG only; DDS and KTX2 images are left out */
    SDL_Surface *c = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_ABGR8888) : NULL;
    if (s) SDL_DestroySurface(s);
    if (!c) { SDL_Log("bpr: texture pack: %s: %s", path, SDL_GetError()); return NULL; }
    const uint32_t size = (uint32_t)(c->w * c->h * 4);
    uint32_t *px = malloc(size);
    const SDL_GPUBufferCreateInfo bi = { .usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, .size = size };
    im->buf = px ? SDL_CreateGPUBuffer(g_dev, &bi) : NULL;
    if (im->buf) {
        for (int y = 0; y < c->h; y++) memcpy(px + y * c->w, (const uint8_t *)c->pixels + y * c->pitch, (size_t)c->w * 4);
        im->w = c->w;
        im->h = c->h;
        queue_upload(px, size, im->buf);
    } else {
        free(px);
    }
    SDL_DestroySurface(c);
    return im->buf ? im : NULL;
}

/* A decoded texture saved under the name a pack would give it, unless one is
 * there already: for making packs. */
static void dump(const psp_draw_state *st, uint64_t ck, uint32_t h, const uint32_t *px, int w, int hh) {
    char name[25], path[1024];
    bpr_pack_name(ck, h, name);
    SDL_snprintf(path, sizeof path, "%s/%s.png", g_dump_dir, name);
    if (SDL_GetPathInfo(path, NULL)) return;
    SDL_Surface *s = SDL_CreateSurfaceFrom(w, hh, SDL_PIXELFORMAT_ABGR8888, (void *)px, st->tex_w * 4);
    if (s) {
        if (!SDL_SavePNG(s, path)) SDL_Log("bpr: texture dump: %s: %s", path, SDL_GetError());
        SDL_DestroySurface(s);
    }
}

/* The texture decoded through psp_tex_fetch, the shared decoder, into a GPU
 * buffer, one per address, format, size and palette; decoded again when its
 * bytes change, checked once a frame. With a texture pack, the pack's image
 * stands in when it names one. max_v: as bpr_pack_key takes it. May flush,
 * so call it before writing a primitive's vertices. */
static const texent *texture(const psp_draw_state *st, int max_v) {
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
            if (g_tex[k].own) SDL_ReleaseGPUBuffer(g_dev, g_tex[k].own);     /* pack images stay */
        memset(g_tex, 0, sizeof g_tex);
        g_ntex = 0;
        i = (uint32_t)key & (MAX_TEX - 1);
    }
    texent *e = &g_tex[i];
    if (e->buf && e->checked == g_frame) return e;
    const uint32_t n = tex_bytes(st);
    const uint8_t *src = psp_mem_ptr(st->tex_addr, n);
    const uint64_t h = hash_bytes(0x84222325CBF29CE4ull, src ? src : (const uint8_t *)"", src ? n : 0);
    if (e->buf && e->hash == h) { e->checked = g_frame; return e; }
    e->filter = 0;
    e->w = st->tex_w;
    e->h = st->tex_h;
    e->sx = e->sy = 1.0f;
    uint64_t ck = 0;
    uint32_t ph = 0;
    const int keyed = (bpr_pack_active() || g_dump_dir) && bpr_pack_key(st, max_v, &ck, &ph);
    int rw = st->tex_w, rh = st->tex_h;
    const char *file = NULL;            /* "": the pack leaves it alone, and it isn't dumped */
    if (keyed && bpr_pack_active()) {
        file = bpr_pack_find(ck, ph, &e->filter, &rw, &rh);
        const image *im = file && *file ? pack_image(file) : NULL;
        if (im) {                       /* the image spans the rw x rh texels the key covers */
            if (!e->key) g_ntex++;
            e->key = key;
            e->hash = h;
            e->checked = g_frame;
            e->buf = im->buf;
            e->w = im->w;
            e->h = im->h;
            e->sx = (float)im->w / (float)rw;
            e->sy = (float)im->h / (float)rh;
            return e;                   /* shortcut: wrapping repeats the image, not rw x rh of it */
        }
    }
    const uint32_t size = (uint32_t)st->tex_w * (uint32_t)st->tex_h * 4;
    if (!e->own) {
        const SDL_GPUBufferCreateInfo bi = { .usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, .size = size };
        e->own = SDL_CreateGPUBuffer(g_dev, &bi);
        if (!e->own) return NULL;
        if (!e->key) g_ntex++;
        e->key = key;
    }
    e->buf = e->own;
    uint32_t *px = malloc(size);
    if (!px) return NULL;
    for (int y = 0; y < st->tex_h; y++)
        for (int x = 0; x < st->tex_w; x++) px[y * st->tex_w + x] = psp_tex_fetch(st, x, y);
    if (keyed && g_dump_dir && !(file && !*file)) dump(st, ck, ph, px, rw, rh);
    e->hash = h;                        /* only now: a failed decode is tried again */
    e->checked = g_frame;
    queue_upload(px, size, e->own);
    return e;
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
        .multisample_state = { .sample_count = g_samples },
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
    if (g_nv + room + 6 > MAX_VERTS || g_nd + 3 > MAX_DRAWS) flush();     /* + a snapshot */

    /* What may flush comes first, before this primitive's vertices go in. */
    target *t = &g_t[g_cur];
    const int have_z = st->zaddr && st->zbw > 0;
    const int z = zbuf_for(have_z ? st->zaddr : 0);
    if (z < 0) return;
    if (t->dirty) snapshot(t, z);       /* before the software draws this primitive into VRAM */
    const texent *te = NULL;
    if (st->tex_enable && !st->clear) {
        int max_v = 0;                  /* transformed: the pack hashes all of a 512-tall texture */
        if (!st->xf)                    /* PPSSPP keeps through-mode V as a u16 */
            for (int i = 0; i < count; i++)
                if (v[i].v > (float)max_v) max_v = v[i].v < 65535.0f ? (int)v[i].v : 65535;
        te = texture(st, max_v);
        if (!te) g_untextured++;
    }
    SDL_GPUBuffer *tex = te ? te->buf : NULL;

    draw_rec d = { .t = g_cur, .z = z, .tex = tex,
                   .sc = { x0 * g_scale, y0 * g_scale, (x1 - x0 + 1) * g_scale, (y1 - y0 + 1) * g_scale },
                   .bc = { 1, 1, 1, 1 } };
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
            if (te->filter) fl |= te->filter == 1 ? F_NEAREST : F_LINEAR;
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
    if (st->dither && !g_full && (!blend || (fl & F_PREMUL)))
        fl |= F_DITHER | (blend && st->blend_op == 2 ? F_DNEG : 0u);
    if (st->xf) fl |= F_ZRANGE;
    if (t->fmt != 3 && !blend && !g_full) fl |= F_QUANT;     /* full colour keeps 8 bits a channel */
    d.pipe = key;
    d.u.u0[0] = fl;
    d.u.u0[1] = st->tex_env;
    d.u.u0[2] = st->fog_color;
    d.u.u0[3] = (uint32_t)t->fmt;
    d.u.u1[0] = (uint32_t)(te ? te->w : st->tex_w);
    d.u.u1[1] = (uint32_t)(te ? te->h : st->tex_h);
    d.u.u3[0] = te ? te->sx : 1.0f;
    d.u.u3[1] = te ? te->sy : 1.0f;
    d.u.u1[2] = (uint32_t)(st->atest_func & 7) | (uint32_t)(st->atest_ref & 0xFF) << 8 |
                (uint32_t)(st->atest_mask & 0xFF) << 16;
    d.u.u1[3] = st->blend_sfix;
    for (int i = 0; i < 16; i++) d.u.dith[i] = st->dither_matrix[i];
    d.u.u2[0] = (uint32_t)st->minz;
    d.u.u2[1] = (uint32_t)st->maxz;
    d.u.u2[2] = (uint32_t)g_scale;      /* the dither matrix steps by PSP pixels */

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
                const SDL_GPUTransferBufferLocation from = { tb, off };
                const SDL_GPUBufferRegion to = { g_up[i].buf, 0, g_up[i].size };
                SDL_UploadToGPUBuffer(copy, &from, &to, true);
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
        /* With MSAA every pass resolves into the picture and keeps the samples for the next. */
        const SDL_GPUColorTargetInfo ci = {
            .texture = g_t[t].ms ? g_t[t].ms : g_t[t].tex, .load_op = SDL_GPU_LOADOP_LOAD,
            .store_op = g_t[t].ms ? SDL_GPU_STOREOP_RESOLVE_AND_STORE : SDL_GPU_STOREOP_STORE,
            .resolve_texture = g_t[t].ms ? g_t[t].tex : NULL };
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

static void write_ppm(const char *path, const uint32_t *px, int w, int h, int stride) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint32_t c = px[y * stride + x];
            fputc((int)(c & 0xFF), f);
            fputc((int)((c >> 8) & 0xFF), f);
            fputc((int)((c >> 16) & 0xFF), f);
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

/* The GPU's frame against guest VRAM, which the software drew (scaled: each
 * scale x scale block's mean against its pixel): the mean absolute difference
 * per channel, and the share of pixels off by more than 8 in any channel.
 * BPR_CHECK_DIR=<folder> saves the first 20 frames that differ (mean above
 * BPR_CHECK_MIN, default 1; from frame BPR_CHECK_FROM on) as PPM pairs, and
 * when scaled the GPU's picture at full size. */
static void check(const target *t) {
    static double sum, worst;
    static uint32_t frames, worst_frame, dumps;
    static uint32_t sw[480 * 272], gq[480 * 272];
    const int sc = g_scale, pw = TW * sc;
    const SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,
                                                 .size = (Uint32)(pw * TH * sc * 4) };
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(g_dev, &ti);
    SDL_GPUCommandBuffer *cmd = tb ? SDL_AcquireGPUCommandBuffer(g_dev) : NULL;
    if (!cmd) { if (tb) SDL_ReleaseGPUTransferBuffer(g_dev, tb); return; }
    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
    const SDL_GPUTextureRegion from = { .texture = t->tex, .w = (Uint32)pw, .h = (Uint32)(TH * sc), .d = 1 };
    const SDL_GPUTextureTransferInfo to = { .transfer_buffer = tb, .pixels_per_row = (Uint32)pw,
                                            .rows_per_layer = (Uint32)(TH * sc) };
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
            uint32_t acc[3] = { 0, 0, 0 };      /* scaled: the sc x sc block's mean */
            for (int j = 0; j < sc; j++)
                for (int i = 0; i < sc; i++) {
                    const uint32_t c = gpu[(y * sc + j) * pw + x * sc + i];
                    for (int k = 0; k < 3; k++) acc[k] += (c >> (8 * k)) & 0xFF;
                }
            const uint32_t n = (uint32_t)(sc * sc);
            const uint32_t g = as_stored((acc[0] + n / 2) / n | (acc[1] + n / 2) / n << 8 | (acc[2] + n / 2) / n << 16,
                                         t->fmt);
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
    const double mad = (double)ad / (480.0 * 272.0 * 3.0);
    sum += mad;
    frames++;
    if (mad > worst) { worst = mad; worst_frame = g_frame; }
    const char *dir = SDL_getenv("BPR_CHECK_DIR"), *min = SDL_getenv("BPR_CHECK_MIN");
    const char *first = SDL_getenv("BPR_CHECK_FROM");
    if (dir && mad > (min ? SDL_atof(min) : 1.0) && g_frame >= (first ? (uint32_t)SDL_atoi(first) : 0u) && dumps < 20) {
        char path[512];
        snprintf(path, sizeof path, "%s/f%06u_gpu.ppm", dir, g_frame);
        write_ppm(path, gq, 480, 272, 480);
        snprintf(path, sizeof path, "%s/f%06u_sw.ppm", dir, g_frame);
        write_ppm(path, sw, 480, 272, 480);
        if (sc > 1) {                   /* and the picture as drawn */
            snprintf(path, sizeof path, "%s/f%06u_gpu_%dx.ppm", dir, g_frame, sc);
            write_ppm(path, gpu, 480 * sc, 272 * sc, pw);
        }
        dumps++;
    }
    SDL_UnmapGPUTransferBuffer(g_dev, tb);
    SDL_ReleaseGPUTransferBuffer(g_dev, tb);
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
    if (g_scale == 0) {     /* the smallest whole multiple that covers the display's height */
        const int h = bpr_platform_display_height();
        g_scale = SDL_clamp((h + TH - 1) / TH, 1, 8);
    }
    for (; g_msaa > 1; g_msaa /= 2) {
        g_samples = g_msaa == 8 ? SDL_GPU_SAMPLECOUNT_8 : g_msaa == 4 ? SDL_GPU_SAMPLECOUNT_4 : SDL_GPU_SAMPLECOUNT_2;
        if (SDL_GPUTextureSupportsSampleCount(g_dev, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, g_samples) &&
            SDL_GPUTextureSupportsSampleCount(g_dev, g_zfmt, g_samples)) break;
    }
    if (g_msaa == 1) g_samples = SDL_GPU_SAMPLECOUNT_1;
    if (g_pack_dir && SDL_GetPathInfo(g_pack_dir, NULL)) {     /* no folder: no pack, nothing said */
        int n = 0;
        char **files = SDL_GlobDirectory(g_pack_dir, "*", 0, &n);
        const char *err = NULL;
        if (bpr_pack_open(g_pack_dir, (const char *const *)files, files ? n : 0, &err) == 0)
            SDL_Log("bpr: texture pack %s", g_pack_dir);
        else
            SDL_Log("bpr: texture pack %s not used: %s", g_pack_dir, err);
        SDL_free(files);
    }
    g_check = SDL_getenv("BPR_CHECK") != NULL;
    SDL_Log("bpr: GPU backend on %s, %dx, MSAA %dx%s%s", SDL_GetGPUDeviceDriver(g_dev), g_scale, g_msaa,
            g_full ? ", full colour" : "", g_check ? ", checked against software" : "");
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
                                           SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                           SDL_GPU_SAMPLECOUNT_1);
        SDL_GPUTexture *ms = g_msaa > 1 ? make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                                       SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, g_samples) : NULL;
        const SDL_GPUBufferCreateInfo bi = { .usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, .size = TW * TH * 4 };
        SDL_GPUBuffer *snap = SDL_CreateGPUBuffer(g_dev, &bi);
        if (!tex || !snap || (g_msaa > 1 && !ms)) return;   /* shortcut: a failed target leaks what was made */
        i = g_nt++;
        g_t[i] = (target){ addr, stride, fmt, tex, ms, snap, 1 };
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
    if (t && t->dirty) snapshot(t, zbuf_for(0));    /* the CPU wrote it: a movie frame, say */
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
