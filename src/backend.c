/* SPDX-License-Identifier: MPL-2.0 */
/* The GPU backend, at the PSP's resolution or a whole multiple of it. See include/bpr/bpr.h.
 *
 * The GPU draws every primitive into a render target per VRAM framebuffer, and
 * the window shows that. Guest VRAM gets the GPU's picture (reduced to 1x) when
 * something reads a framebuffer: the game's CPU, a block transfer, a texture,
 * a host screenshot. What the CPU writes there goes back to the GPU. With
 * BPR_SOFTWARE=1 or BPR_CHECK, psprecomp's software rasterizer also draws every
 * primitive into VRAM, which then stays exact and is compared with the GPU's
 * picture frame by frame (BPR_CHECK); it takes over drawing into VRAM as well
 * from the first primitive this path leaves to it.
 *
 * Primitives are collected into one vertex buffer and a list of draws, and
 * sent to the GPU when the game presents a frame or the buffers fill: one
 * command buffer, recorded and submitted on the calling thread. */

#include "bpr/bpr.h"
#include "internal.h"
#include "prims.h"
#include "texpack.h"
#include "frames.h"
#include "acoustics.h"
#include "psprecomp/mem.h"

#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shaders/ge_dxil.h"
#include "shaders/ge_spirv.h"
#include "shaders/ge_msl.h"
#include "upscale.h"

#define TW 512              /* every render target's texture: the widest PSP framebuffer */
#define TH 512              /* a redrawn frame's pictures (smoothing) */
#define DRAW_ROWS 1024      /* the rows a target or depth buffer grows to, as the software draws */
#define DRAW_COLS 1024      /* the columns the software draws to: past a stride, into the next rows */
#define SH 272              /* the rows a picture shows */
#define MAX_VERTS   (1 << 16)
#define MAX_DRAWS   8192
#define MAX_TARGETS 8
#define MAX_ZBUFS   4
#define MAX_PIPES   256
#define MAX_TEX     1024    /* a power of two: the texture cache is open-addressed */
#define MAX_UPLOADS 64
#define UPLOAD_BYTES (256u << 20)         /* a batch's uploads, at most (one larger goes alone) */
#define PIECE       ((MAX_VERTS - 12) / 72 * 6) /* input vertices whose triangles fit a batch (BPR_TRIS_MAX): longer primitives are split */

/* shaders/ge.hlsl's cbuffer U, and its flag bits. */
typedef struct { uint32_t u0[4], u1[4]; int32_t dith[16]; uint32_t u2[4]; float u3[4]; uint32_t u4[4], u5[4], lsz[12], u6[4]; } frag_u;
enum {
    F_CLEAR = 1u << 0, F_TEX = 1u << 1, F_TFUNC = 2, F_TALPHA = 1u << 5, F_TDOUBLE = 1u << 6,
    F_CLAMPU = 1u << 7, F_CLAMPV = 1u << 8, F_ATEST = 1u << 9, F_FOG = 1u << 10, F_DITHER = 1u << 11,
    F_ZRANGE = 1u << 12, F_PREMUL = 1u << 13, F_SRC = 14, F_QUANT = 1u << 18, F_DNEG = 1u << 19,
    F_REST = 1u << 20, F_COPY = 1u << 21, F_NEAREST = 1u << 22, F_LINEAR = 1u << 23, F_VIDEO = 1u << 24,
    F_CTEST = 1u << 25, F_MIPS = 1u << 26, F_ADOUBLE = 1u << 27, F_DREAD = 1u << 28, F_SFAIL = 1u << 29,
    F_SZFAIL = 1u << 30
};
#define F_STEST 0x80000000u         /* past an enum's int */

/* tex: the picture, scale x the PSP's size; ms: what is drawn into with MSAA
 * (resolved into tex); snap: guest VRAM decoded, for snapshot(). */
typedef struct {
    uint32_t addr, stride;
    int fmt;
    SDL_GPUTexture *tex, *ms;
    SDL_GPUBuffer *snap;
    int dirty;
    int fresh;                      /* cleared to black by the next pass (a redrawn frame's) */
    uint32_t shown;                 /* g_frame + 1 when last presented: widescreen draws only into those */
    float wide;                     /* the aspect its picture was drawn at (wide()), 0 the PSP's */
    int grown;                      /* fit() made its textures taller: the next snapshot is its own picture back */
    /* Without software drawing (g_sw): stale, the GPU drew here since VRAM last had its
     * picture, inside dx0..dy1 (what a copy-back writes); wx0..wy1, what the CPU wrote
     * since the last snapshot, which then copies only that (VRAM elsewhere is stale). */
    int stale, dx0, dy0, dx1, dy1, wx0, wy0, wx1, wy1;
    int unresolved;                 /* MSAA: ms has draws tex doesn't yet (resolve) */
    int h;                          /* rows of VRAM it covers: SH, or as far down as it was drawn */
    int rows;                       /* its textures' rows: SH, 512 or DRAW_ROWS, grown with h (fit) */
    uint32_t gen;                   /* counts changes to its picture: a texture taken from it is current while it holds */
    uint64_t seq;                   /* the draw that last made it stale (g_seq): vram_read syncs the oldest first */
} target;
/* dirty: VRAM holds depth the GPU buffer lacks -- a new buffer, a primitive the
 * software drew, or the CPU writing there -- so VRAM (zbw wide) replaces the
 * buffer before its next GPU draw; snap holds that copy. stale: the GPU wrote
 * depth since VRAM last had it, inside dx0..dy1 (what zsync copies back). */
typedef struct {
    uint32_t addr; SDL_GPUTexture *tex; int fresh, dirty; uint32_t zbw; SDL_GPUBuffer *snap; int h;
    int stale, dx0, dy0, dx1, dy1;
    int rows;                       /* its texture's rows: at least those of the targets it is drawn with */
    /* With MSAA its depth as colour too, which every pass writes beside the picture: per
     * sample, and resolved for zsync (a multisampled depth buffer can't be read back). */
    SDL_GPUTexture *zc, *zr;
    int readable;                   /* tex (zr with MSAA) can be sampled: packed into g_vm on the GPU (cs_zpack) */
    uint64_t seq;                   /* as target's */
    uint64_t used;                  /* when zbuf_for last named it (g_zuse) */
} zbuf;
typedef struct { uint32_t key; SDL_GPUGraphicsPipeline *p; } pipe;
/* own: the decoded texture; buf: what draws read, own or a pack's image of
 * w x h texels, which u and v are scaled by sx, sy to reach; filter: the
 * pack's (0 the game's, 1 nearest, 2 linear). */
/* nlev: the pack's levels when it replaces the texture, else the game's mip levels
 * decoded one after another (0: level 0 alone); seen:
 * PPSSPP's maxSeenV for a 512-tall texture, how much of it is hashed. */
typedef struct {
    uint64_t key, hash;
    uint32_t checked;
    uint64_t at;                    /* g_seq when checked: a target or depth drawn over it since is newer */
    uint32_t lo, hi;                /* the guest bytes its levels span, for tex_written */
    uint64_t src;                   /* built on the GPU (gpu_texels): what it was built from; 0: decoded */
    SDL_GPUBuffer *own, *buf;
    uint32_t own_size;              /* own's bytes: an upscaled texture's are more than its texels' */
    int w, h, filter, nlev, seen;
    int up;                         /* bpr_backend_upscale's factor its texels are at (0 or 1: none) */
    uint32_t decoded;               /* g_frame when its texels were last decoded */
    int later;                      /* to be upscaled once its texels hold still and a worker has room */
    int pending;                    /* a worker has its texels (up_install) */
    int ctest;                      /* drawn with a colour test: kept at the game's texels (exact colours) */
    uint32_t changed;               /* g_frame its texels were last new (decoded with a new hash) */
    float sx, sy;
} texent;
/* A pack's image, its levels one after another, loaded once, shared by
 * every texture it stands for; w x h: level 0, padded for a hash range.
 * bytes, used: its size and the frame it was last drawn, for the budget;
 * evicted: let go for the budget, loaded again when next drawn. */
typedef struct { char *file; SDL_GPUBuffer *buf; int w, h, nlev; size_t bytes; uint32_t used; int evicted; } image;
typedef struct {
    int first, count, t, z;
    uint32_t pipe;
    frag_u u;
    SDL_GPUBuffer *tex;
    SDL_Rect sc;
    SDL_FColor bc;
    /* F_DREAD: pa, pc the pipelines of its passes for the pixels the stencil test fails and
     * for those depth fails (0: none); copy: the target's pixels in box go to the shader first. */
    uint32_t pa, pc;
    int copy;
    SDL_Rect box;
    int rows;                       /* the rows of the texture its vertices are made for */
} draw_rec;
/* Data for the next flush's copy pass: decoded texels or a VRAM snapshot, to a buffer. */
typedef struct { void *data; uint32_t size; SDL_GPUBuffer *buf; } upload;

static SDL_GPUDevice *g_dev;
/* Decoded texels and VRAM snapshots: the shader reads them, texels.hlsl writes a texture's from a target. */
#define TEXEL_USAGE (SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE)
static SDL_GPUComputePipeline *g_pack, *g_decode, *g_zpack;  /* texels.hlsl: textures over GPU pictures (gpu_texels) */
static SDL_GPUBuffer *g_vm;             /* guest VRAM as copy-backs would have left it (vm_flush) */
#define VM_PAGE 4096u
#define VM_PAGES (0x00200000u / VM_PAGE)
static void vm_flush(uint32_t addr, uint32_t size);
static void tex_written(uint32_t addr, uint32_t size);
static void vram_sync(target *t);
static void *download_buffer(SDL_GPUBuffer *buf, uint32_t off, uint32_t n);
static SDL_GPUShader *g_vs, *g_ps, *g_pz, *g_pm;   /* g_pz: VRAM depth over a depth buffer; g_pm: g_ps for MSAA */
static SDL_GPUTextureFormat g_zfmt, g_zcfmt;     /* depth, and with MSAA depth as colour (zbuf zc) */
static SDL_GPUBuffer *g_dummy;
static SDL_GPUTexture *g_dtex, *g_rdtex;   /* what F_DREAD draws read: the game's, and a redrawn frame's */
static int g_drows;                         /* g_dtex's rows, grown with the targets that read it */
static SDL_GPUSampler *g_dsamp;
static target g_t[MAX_TARGETS];
static int g_nt, g_cur = -1;
static zbuf g_z[MAX_ZBUFS];
static int g_nz;
static pipe g_pipes[MAX_PIPES];
static int g_npipes;
static uint64_t g_pipe_ns, g_pipe_worst;    /* making pipelines while drawing */
static uint64_t g_warm_ns;                  /* making the ones listed, at start */
static int g_nwarm, g_warmed;               /* listed; made by the start-up thread */
#define MAX_WARM    (MAX_PIPES / 2)        /* the rest kept for what the game draws */
static uint32_t g_warm[MAX_WARM];
static char *g_pipe_path;                   /* bpr_backend_pipeline_cache */
static int g_pipe_record;                   /* after init: new pipelines go on the list */
#define PIPE_LIST_HEAD "bpr-pipelines 1"    /* the key's layout: a new one, a new number */
static texent g_tex[MAX_TEX];
static image *g_img;
static int g_nimg;
static size_t g_img_bytes;              /* pack images on the GPU (image_budget) */
static uint64_t g_img_evicted;
static char **g_pack_dirs, *g_dump_dir, *g_game;    /* bpr_backend_texture_packs, _textures, _game */
static int g_npack_dirs;
/* Where videos were decoded lately (bpr_video_upload), for 4 frames. */
static struct { uint32_t addr, size, frame; } g_video[8];
static int g_ntex;
/* Vertices and draws waiting for a command buffer, and the vertex buffer
 * they go to. */
typedef struct {
    bpr_vert *v;
    int nv;
    draw_rec *d;
    int nd;
    SDL_GPUBuffer *vbuf;
    SDL_GPUTransferBuffer *tb;          /* the uploads' way in, kept and cycled (upload_all) */
    uint32_t tbsize;
} batch;
static batch g_b;                   /* the game's, sent on its thread */
static upload g_up[MAX_UPLOADS];
static int g_nup;
static uint64_t g_upbytes;              /* g_up's bytes */
static uint32_t g_frame;
static void *g_picture;                /* SDL_SetAtomicPointer / SDL_GetAtomicPointer */
static int g_scale = 1, g_msaa = 1, g_full;     /* bpr_backend_options */
static SDL_AtomicInt g_aniso = { 1 };           /* bpr_backend_anisotropy: set from any thread */
static int g_smooth;                            /* bpr_backend_smooth */
static bpr_camera_capture g_cam_capture;        /* bpr_backend_camera */
static bpr_camera_move g_cam_move;
static SDL_GPUSampleCount g_samples = SDL_GPU_SAMPLECOUNT_1;
static int g_check;
static uint64_t g_seq;              /* counts GPU draws, for target and zbuf's seq */
/* The software rasterizer draws every primitive into VRAM too: BPR_SOFTWARE=1 or BPR_CHECK, or
 * from the first primitive this path leaves to it. Otherwise VRAM gets the GPU's picture only
 * when something reads it (vram_sync). */
static int g_sw;
static int g_one;                       /* the software draws this primitive (software_one) */
static int g_blend_rounds = 1;          /* the GPU's blend unit rounds a product as mul8 (blend_rounds) */
static uint64_t g_taken;           /* take_over's syncs: another target drawn over a target's bytes */
static uint64_t g_untextured, g_soft, g_syncs, g_cmiss, g_dreads, g_zsyncs, g_zmiss, g_from_gpu, g_relaid;

/* Widescreen (bpr_backend_widescreen): aspects x 1000. The widest asked for, the window's
 * (the platform layer's, each present), the shown picture's (0: the PSP's). */
#define PSP_ASPECT (480.0f / 272.0f)
static SDL_AtomicInt g_wide_max, g_wide_win, g_msaa_n, g_wide_hud;
static int g_wide_one;                  /* the primitive wide() squeezed mapped its texture one to one before */
/* This frame's CPU reads of pictures drawn wide (bytes, and their aspect): a whole buffer the CPU
 * writes after reading about as much is a copy of the frame, which keeps its aspect (snapshot). */
static uint64_t g_cpu_wide_bytes;
static float g_cpu_wide_a;
/* The shown picture and the aspect it was drawn at, published together (g_picture points at one),
 * so the window never pairs one frame's aspect with another's picture. shortcut: a reader that
 * stalls through 8 presents could read a reused slot; a lock if a host ever reads that slowly. */
static struct shown_pic { SDL_GPUTexture *tex; float aspect; } g_pics[8];
static unsigned g_npic;
static float g_wide_k = 1.0f;           /* this frame's: 3D's x squeezed by it about the viewport's middle */
static float g_wide_a;                  /* the aspect it draws at */
static void wide_frame(void);

/* Texture upscaling (bpr_backend_upscale): the factor asked for, and the one the cache holds. */
static SDL_AtomicInt g_up_want;
static int g_upscale;
static uint64_t g_own_bytes;            /* the texture cache's own buffers */
#define UP_BYTES (1024ull << 20)        /* the cache's buffers, past which textures stay at the game's size */
#define UP_QUEUE 256                    /* textures waiting for a worker, at most */
/* The filter runs on worker threads (up_worker): a texture is drawn at the game's size until its
 * job comes back, and up_install puts the result in at a present. */
typedef struct upjob {
    struct upjob *next;
    uint64_t key, hash;                 /* the texture and texels it was filtered from */
    uint32_t gen;                       /* g_up_gen then: a factor change drops it */
    int up, flags, levels, lw[8], lh[8];
    uint32_t size, need;                /* the game's bytes and the upscaled, all levels */
    uint32_t *px, *out;                 /* the game's texels, and the filtered ones (NULL: no memory) */
} upjob;
static SDL_Mutex *g_up_mu;
static SDL_Condition *g_up_cv;
static SDL_Thread *g_up_th[4];
static int g_up_nth, g_up_quit;
static upjob *g_up_todo, *g_up_last, *g_up_done;   /* under g_up_mu */
static SDL_AtomicInt g_up_waiting;      /* jobs not yet put in (queued, filtering or done) */
static SDL_AtomicInt g_up_ndone;        /* jobs done, waiting for up_install */
static uint64_t g_up_bytes;             /* texels copied for jobs not yet put in (game thread) */
static int g_up_failed;                 /* no worker could be made: upscaling stays off */
static uint64_t g_present_ns;           /* the last present (SDL_GetTicksNS) */
static SDL_GPUFence *g_inflight[2];     /* the last two frames' ends on the GPU (bpr_present) */
#define UP_QUEUE_BYTES (256ull << 20)
static uint32_t g_up_gen;
void bpr_backend_upscale(int factor) { SDL_SetAtomicInt(&g_up_want, factor >= 2 ? SDL_min(factor, 4) : 0); }

void bpr_backend_widescreen(float max_aspect) {
    SDL_SetAtomicInt(&g_wide_max, max_aspect > PSP_ASPECT ? (int)(SDL_min(max_aspect, 8.0f) * 1000.0f + 0.5f) : 0);
}
void bpr_backend_widescreen_hud(int mode) { SDL_SetAtomicInt(&g_wide_hud, mode == BPR_HUD_EDGES ? BPR_HUD_EDGES : BPR_HUD_MIDDLE); }
void bpr_backend_window_aspect(float aspect) { SDL_SetAtomicInt(&g_wide_win, (int)(aspect * 1000.0f + 0.5f)); }
float bpr_backend_aspect(void) {
    float a;
    bpr_backend_picture(NULL, &a);
    return a;
}

SDL_GPUDevice *bpr_backend_device(void) { return g_dev; }
int bpr_backend_msaa(void) { const int n = SDL_GetAtomicInt(&g_msaa_n); return n ? n : 1; }

SDL_GPUTexture *bpr_backend_picture(int *scale, float *aspect) {
    const struct shown_pic *p = (const struct shown_pic *)SDL_GetAtomicPointer(&g_picture);
    SDL_GPUTexture *t = p ? p->tex : NULL;
    if (aspect) *aspect = p && p->aspect > 0 ? p->aspect : PSP_ASPECT;
    if (t && scale) *scale = g_scale;   /* after the load: init sets g_scale before the first picture */
    return t;
}

void bpr_backend_texture_packs(const char *const *dirs, int n) {
    if (g_dev) return;
    for (int i = 0; i < g_npack_dirs; i++) SDL_free(g_pack_dirs[i]);
    SDL_free(g_pack_dirs);
    g_pack_dirs = n > 0 ? SDL_calloc((size_t)n, sizeof *g_pack_dirs) : NULL;
    g_npack_dirs = 0;
    for (int i = 0; g_pack_dirs && i < n; i++)
        if (dirs[i] && (g_pack_dirs[g_npack_dirs] = SDL_strdup(dirs[i])) != NULL) g_npack_dirs++;
}

void bpr_backend_textures(const char *pack_dir, const char *dump_dir) {
    if (g_dev) return;
    bpr_backend_texture_packs(&pack_dir, pack_dir ? 1 : 0);
    SDL_free(g_dump_dir);
    g_dump_dir = dump_dir ? SDL_strdup(dump_dir) : NULL;
    if (g_dump_dir) SDL_CreateDirectory(g_dump_dir);
}

void bpr_backend_game(const char *disc_id) {
    if (g_dev) return;
    SDL_free(g_game);
    g_game = disc_id ? SDL_strdup(disc_id) : NULL;
}

void bpr_backend_smooth(int on) {
    if (!g_dev) g_smooth = on != 0;
}

int bpr_backend_smoothing(void) { return g_smooth; }

void bpr_backend_camera(bpr_camera_capture capture, bpr_camera_move move) {
    if (g_dev) return;
    g_cam_capture = capture;
    g_cam_move = move;
}

void bpr_backend_options(int scale, int msaa, int full_colour) {
    if (g_dev) return;                  /* targets are made at init's size */
    g_scale = scale < 0 ? 1 : scale > 8 ? 8 : scale;     /* 0: the display's, at init */
    g_msaa = msaa >= 8 ? 8 : msaa >= 4 ? 4 : msaa >= 2 ? 2 : 1;
    g_full = full_colour != 0;
}

/* ---- geometry-aware reverb (acoustics.c) ---- */

#define ROOM_TRIS 32768                 /* triangles kept a frame; past it, the rest are left out */
static uint32_t vram_addr(uint32_t a);
static SDL_AtomicU32 g_room_upm;        /* the game's units in a metre, as float bits; 0: off */
static SDL_AtomicInt g_room_gen;        /* times turned off: the drawing path starts afresh at a new one */
static int g_room_seen;                 /* the generation the drawing path's state belongs to */
static bpr_acv *g_acv;                  /* the frame's triangles, 3 vertices each */
static uint32_t *g_actgt;               /* the target each was drawn into */
static int g_nac;                       /* triangles kept */
static uint32_t g_room_tgt[16];         /* the targets drawn into since the last present */
static float g_room_view[16][12];       /* each one's view and projection, from its last draw that kept triangles */
static float g_room_proj[16][16];
static int g_room_has_xf[16];
static float g_room_upsum[16][3];       /* the world's up as each draw's world matrix has it, by triangles */
#define ROOM_EVERY 4                    /* drawn frames to an estimate: the others keep nothing */
#define WORLD_TRIS 65536                /* the world kept across frames (bpr_world) */
static float *g_acw;                    /* the frame's triangles in world space, metres, 9 floats each */
static float *g_acl;                    /* and in model space (as handed over), to match them across frames */
static uint32_t *g_awtgt;               /* the target each was drawn into */
static int g_naw;
static unsigned g_room_tick;            /* drawn frames shown: an estimate at each ROOM_EVERY-th */
static int g_room_ntgt, g_room_ovf;     /* ovf: more targets than the set holds */
static SDL_SpinLock g_room_lock;
static bpr_room g_room = { 0, 1, 0 };   /* the room the reverb uses, under g_room_lock */
static bpr_reverb_state g_reverb;       /* static: nothing allocated on the audio thread */
static uint64_t g_room_ns;              /* time the estimate took on the drawing path (BPR_ROOM_LOG) */

/* The estimate itself runs on a thread of its own (room_work), off the drawing path: at each
 * ROOM_EVERY-th present the frame's triangles are handed over in g_job, whose buffers swap with
 * the drawing path's. A present that finds the last one still being worked on waits for it, so
 * every estimate is made, in order, as on the drawing path. Without the thread, room_work runs
 * there. */
typedef struct {
    bpr_acv *acv;                       /* the triangles handed over, as room_keep kept them */
    float *acw, *acl;
    int n, nw, xf, gen;                 /* xf: view, proj, up and upv were known */
    float view[12], proj[16], up[3], upv[3], s;
    double ms;                          /* the drawing path's share, for the log */
} room_job;
static room_job g_job;
static SDL_Thread *g_room_th;
static SDL_Mutex *g_room_mu;
static SDL_Condition *g_room_cv;
static int g_job_full, g_room_quit;     /* under g_room_mu */
static bpr_world *g_world;              /* the room's thread's from here on */
static bpr_room g_room_eased = { 0, 1, 0 };
static int g_room_set, g_room_wseen;    /* wseen: the generation the world belongs to */

static float room_upm(void) {
    const Uint32 b = SDL_GetAtomicU32(&g_room_upm);
    float f;
    SDL_memcpy(&f, &b, sizeof f);
    return f;
}

void bpr_backend_room(float units_per_metre) {
    const float u = SDL_isinf(units_per_metre) || !(units_per_metre > 0) ? 0 : units_per_metre;
    Uint32 b;
    SDL_memcpy(&b, &u, sizeof b);
    /* Under the lock room_frame publishes under: an estimate begun before this is not published
     * after it. Off: dry now, and the drawing path starts afresh at the new generation. */
    SDL_LockSpinlock(&g_room_lock);
    SDL_SetAtomicU32(&g_room_upm, b);
    if (u == 0) {
        SDL_AddAtomicInt(&g_room_gen, 1);
        g_room = (bpr_room){ 0, 1, 0 };
    }
    SDL_UnlockSpinlock(&g_room_lock);
}

/* On the drawing path: its state started afresh if the reverb was turned off since. */
static int room_sync(void) {
    const int gen = SDL_GetAtomicInt(&g_room_gen);
    if (gen != g_room_seen) {
        g_nac = g_naw = g_room_ntgt = g_room_ovf = 0;
        g_room_seen = gen;              /* the room's thread starts afresh at it too */
    }
    return gen;
}

bpr_room bpr_backend_room_now(void) {
    SDL_LockSpinlock(&g_room_lock);
    const bpr_room r = g_room;
    SDL_UnlockSpinlock(&g_room_lock);
    return r;
}

void bpr_reverb(const int16_t *send, int16_t *mix, int frames, int rate) {
    bpr_reverb_run(&g_reverb, bpr_backend_room_now(), send, mix, frames, rate);
}

/* An opaque 3D primitive's triangles (transformed, depth tested and written, not culled, on
 * screen), in view space, with the target they were drawn into. A triangle with a corner
 * behind the eye is left out (not clipped). */
static void room_keep(int prim, const psp_vertex *v, int count, const psp_draw_state *st, uint32_t target) {
    room_sync();
    const float upm = room_upm();
    if (upm <= 0) return;
    const uint32_t tgt = vram_addr(target);
    int slot = -1;
    for (int i = 0; i < g_room_ntgt && slot < 0; i++)
        if (g_room_tgt[i] == tgt) slot = i;
    if (slot < 0) {
        if (g_room_ntgt < 16) {
            slot = g_room_ntgt++;
            g_room_tgt[slot] = tgt;
            g_room_has_xf[slot] = 0;
            g_room_upsum[slot][0] = g_room_upsum[slot][1] = g_room_upsum[slot][2] = 0;
        } else g_room_ovf = 1;
    }
    if (!st->xf || st->clear || !st->ztest || !st->zwrite) return;
    if (bpr_room_at_eye(st->xf->view, st->xf->world, 1.0f / upm)) return;   /* a sky round the camera */
    if (prim != PSP_PRIM_TRIANGLES && prim != PSP_PRIM_TRIANGLE_STRIP && prim != PSP_PRIM_TRIANGLE_FAN) return;
    if (g_room_tick % ROOM_EVERY) return;  /* not a frame the room is estimated from */
    const uint64_t t0 = SDL_GetTicksNS();
    if (!g_acv) {
        if (g_room_mu) {                /* g_job's buffers are set here: none being worked on */
            SDL_LockMutex(g_room_mu);
            while (g_job_full) SDL_WaitCondition(g_room_cv, g_room_mu);
            SDL_UnlockMutex(g_room_mu);
        }
        g_acv = malloc(sizeof *g_acv * 3 * ROOM_TRIS);
        g_actgt = malloc(sizeof *g_actgt * ROOM_TRIS);
        g_acw = malloc(sizeof *g_acw * 9 * ROOM_TRIS);
        g_acl = malloc(sizeof *g_acl * 9 * ROOM_TRIS);
        g_awtgt = malloc(sizeof *g_awtgt * ROOM_TRIS);
        g_job.acv = malloc(sizeof *g_job.acv * 3 * ROOM_TRIS);     /* the set the room's thread works on */
        g_job.acw = malloc(sizeof *g_job.acw * 9 * ROOM_TRIS);
        g_job.acl = malloc(sizeof *g_job.acl * 9 * ROOM_TRIS);
        if (!g_acv || !g_actgt || !g_acw || !g_acl || !g_awtgt || !g_job.acv || !g_job.acw || !g_job.acl) {
            free(g_acv), free(g_actgt), free(g_acw), free(g_acl), free(g_awtgt);
            free(g_job.acv), free(g_job.acw), free(g_job.acl);
            g_acv = NULL, g_actgt = NULL, g_acw = NULL, g_acl = NULL, g_awtgt = NULL;
            g_job.acv = NULL, g_job.acw = NULL, g_job.acl = NULL;
            return;
        }
    }
    const int cull = st->cull ? (st->cull_ccw ? 1 : -1) : 0;   /* as prims.c's bpr_triangles */
    float m[12];
    bpr_mat_mul(st->xf->view, st->xf->world, m);
    const float s = 1.0f / upm;
    const int kept0 = g_nac;
    const int n = prim == PSP_PRIM_TRIANGLES ? count / 3 : count - 2;
    for (int t = 0; t < n && g_nac < ROOM_TRIS; t++) {
        const int k[3] = { prim == PSP_PRIM_TRIANGLES ? 3 * t : prim == PSP_PRIM_TRIANGLE_FAN ? 0 : t,
                           prim == PSP_PRIM_TRIANGLES ? 3 * t + 1 : t + 1, prim == PSP_PRIM_TRIANGLES ? 3 * t + 2 : t + 2 };
        const psp_vertex *a = &v[k[0]], *b = &v[k[1]], *c = &v[k[2]];
        if (a->behind || b->behind || c->behind || !(a->w > 0 && b->w > 0 && c->w > 0)) continue;
        const int64_t area = ((int64_t)b->x - a->x) * ((int64_t)c->y - a->y) - ((int64_t)b->y - a->y) * ((int64_t)c->x - a->x);
        const int cl = prim == PSP_PRIM_TRIANGLE_STRIP && (t & 1) ? -cull : cull;   /* odd strip triangles wind back */
        if (area == 0 || (cl > 0 && area < 0) || (cl < 0 && area > 0)) continue;
        const int x0 = SDL_min(a->x, SDL_min(b->x, c->x)), x1 = SDL_max(a->x, SDL_max(b->x, c->x));
        const int y0 = SDL_min(a->y, SDL_min(b->y, c->y)), y1 = SDL_max(a->y, SDL_max(b->y, c->y));
        if (x1 < 0 || y1 < 0 || x0 > 480 * 16 || y0 > 272 * 16) continue;     /* off screen */
        for (int j = 0; j < 3; j++) {
            const psp_vertex *p = &v[k[j]];
            bpr_acv *o = &g_acv[3 * g_nac + j];
            o->sx = (float)p->x / 16.0f;
            o->sy = (float)p->y / 16.0f;
            o->iw = 1.0f / p->w;
            for (int e = 0; e < 3; e++)
                o->p[e] = (m[e] * p->pos[0] + m[3 + e] * p->pos[1] + m[6 + e] * p->pos[2] + m[9 + e]) * s;
        }
        g_actgt[g_nac++] = tgt;
    }
    /* All of its triangles in world space, for the world kept across frames: behind the eye, off
     * screen or facing away, they are still there to be heard. */
    const int kept_w = g_naw;
    const float *wm = st->xf->world;
    for (int t = 0; t < n && g_naw < ROOM_TRIS; t++) {
        const int k[3] = { prim == PSP_PRIM_TRIANGLES ? 3 * t : prim == PSP_PRIM_TRIANGLE_FAN ? 0 : t,
                           prim == PSP_PRIM_TRIANGLES ? 3 * t + 1 : t + 1, prim == PSP_PRIM_TRIANGLES ? 3 * t + 2 : t + 2 };
        float *o = &g_acw[9 * g_naw];
        for (int j = 0; j < 3; j++) {
            const float *q = v[k[j]].pos;
            memcpy(&g_acl[9 * g_naw + 3 * j], q, sizeof *q * 3);
            for (int e = 0; e < 3; e++) o[3 * j + e] = (wm[e] * q[0] + wm[3 + e] * q[1] + wm[6 + e] * q[2] + wm[9 + e]) * s;
        }
        g_awtgt[g_naw++] = tgt;
    }
    /* The world's up in this space: where the world matrix takes the model's +y (as the PSP's
     * games build their models; a camera the game puts there turns it), weighted by the triangles
     * drawn. Surfaces facing it are floor. */
    const float yl = sqrtf(wm[3] * wm[3] + wm[4] * wm[4] + wm[5] * wm[5]);
    if (slot >= 0 && g_naw > kept_w && yl > 0 && isfinite(yl))
        for (int e = 0; e < 3; e++) g_room_upsum[slot][e] += wm[3 + e] / yl * (float)(g_naw - kept_w);
    /* This target's view and projection, from a draw that kept triangles: the rays start at its
     * eye. */
    if (slot >= 0 && (g_nac > kept0 || g_naw > kept_w)) {
        memcpy(g_room_view[slot], st->xf->view, sizeof g_room_view[slot]);
        memcpy(g_room_proj[slot], st->xf->proj, sizeof g_room_proj[slot]);
        g_room_has_xf[slot] = 1;
    }
    g_room_ns += SDL_GetTicksNS() - t0;
}

/* On the room's thread (or the drawing path, without it): the world kept across frames, and rays
 * from the camera in every direction through it, or the view alone until enough is kept (or out of
 * memory); eased into the room the reverb uses. */
static void room_work(const room_job *j) {
    const uint64_t t0 = SDL_GetTicksNS();
    if (j->gen != g_room_wseen) {       /* turned off since: start afresh */
        bpr_world_clear(g_world);
        g_room_eased = (bpr_room){ 0, 1, 0 };
        g_room_set = 0;
        g_room_wseen = j->gen;
    }
    bpr_room e = { 0, 1, 0 };
    if (!g_world) g_world = bpr_world_new(WORLD_TRIS);
    int ok = 0, cut = 0;
    if (g_world && j->xf) {
        cut = bpr_world_update(g_world, j->acw, j->acl, j->nw, j->view, j->proj, j->up, j->s);
        ok = bpr_world_room(g_world, &e);
    }
    if (!ok) e = bpr_room_estimate(j->acv, j->n, 480, 272, j->xf ? j->upv : NULL);
    static int log = -1;                /* BPR_ROOM_LOG=1: how it was measured, about once a second */
    static unsigned logged;
    if (log < 0) {
        const char *rl = SDL_getenv("BPR_ROOM_LOG");
        log = rl && rl[0] && SDL_strcmp(rl, "0") != 0;   /* 0 or empty: off, as BPR_CHECK */
    }
    if (log && (cut || logged++ % 16 == 0))
        SDL_Log("bpr room: %s, %d triangles drawn, %d kept%s: %.1f m, %.0f%% open, decay %.2f s (%.2f ms on the drawing path, %.2f %s)",
                ok ? "rays" : "view", j->nw, bpr_world_count(g_world), cut ? " (a new place)" : "", e.size, e.open * 100, e.decay,
                j->ms, (double)(SDL_GetTicksNS() - t0) / 1e6, g_room_th ? "on the room's thread" : "more on it");
    const float k = g_room_set ? 0.45f : 1.0f;     /* about 0.15 a frame */
    g_room_eased.size += (e.size - g_room_eased.size) * k;
    g_room_eased.open += (e.open - g_room_eased.open) * k;
    g_room_eased.decay += (e.decay - g_room_eased.decay) * k;
    g_room_set = 1;
    SDL_LockSpinlock(&g_room_lock);
    if (SDL_GetAtomicInt(&g_room_gen) == j->gen && room_upm() > 0) g_room = g_room_eased;  /* not turned off meanwhile */
    SDL_UnlockSpinlock(&g_room_lock);
}

static int SDLCALL room_worker(void *unused) {
    (void)unused;
    SDL_LockMutex(g_room_mu);
    for (;;) {
        while (!g_job_full && !g_room_quit) SDL_WaitCondition(g_room_cv, g_room_mu);
        if (!g_job_full) break;         /* told to stop, nothing left to do */
        SDL_UnlockMutex(g_room_mu);
        room_work(&g_job);
        SDL_LockMutex(g_room_mu);
        g_job_full = 0;
        SDL_BroadcastCondition(g_room_cv);
    }
    SDL_UnlockMutex(g_room_mu);
    return 0;
}

/* The room's thread, started at the first estimate; 0 if it can't be (room_work then runs on the
 * drawing path). */
static int room_thread(void) {
    static int failed;
    if (g_room_th || failed) return g_room_th != NULL;
    g_room_mu = SDL_CreateMutex();
    g_room_cv = SDL_CreateCondition();
    if (g_room_mu && g_room_cv) g_room_th = SDL_CreateThread(room_worker, "bpr room", NULL);
    if (!g_room_th) {
        SDL_Log("bpr: no thread for the room, estimated on the drawing path: %s", SDL_GetError());
        SDL_DestroyCondition(g_room_cv), SDL_DestroyMutex(g_room_mu);
        g_room_cv = NULL, g_room_mu = NULL;
        failed = 1;
    }
    return g_room_th != NULL;
}

/* At bpr_shutdown: the estimate being made finished, then the thread stopped. */
static void room_stop(void) {
    if (!g_room_th) return;
    SDL_LockMutex(g_room_mu);
    g_room_quit = 1;
    SDL_BroadcastCondition(g_room_cv);
    SDL_UnlockMutex(g_room_mu);
    SDL_WaitThread(g_room_th, NULL);
    SDL_DestroyCondition(g_room_cv), SDL_DestroyMutex(g_room_mu);
    g_room_th = NULL, g_room_cv = NULL, g_room_mu = NULL;
    g_room_quit = 0;
}

/* At a present of the picture at addr: the room from the triangles drawn into it, eased into the
 * one the reverb uses. A picture not drawn into since the last present (one shown again) leaves
 * the room, and what was kept for the others, as they are. */
static void room_frame(uint32_t addr) {
    const int gen = room_sync();
    const float upm = room_upm();       /* read once: it may be turned off while this waits below */
    if (upm <= 0) return;
    const uint32_t shown = vram_addr(addr);
    int drawn = g_room_ovf;             /* the set overflowed: it may have been */
    int xf = -1;
    for (int i = 0; i < g_room_ntgt; i++)
        if (g_room_tgt[i] == shown) {
            drawn = 1;
            if (g_room_has_xf[i]) xf = i;
        }
    if (!drawn) {
        /* shown again, or a picture copied rather than drawn: nothing new for it. A full buffer
         * nothing shown has used is let go, so the next frames are kept. */
        if (g_nac >= ROOM_TRIS || g_naw >= ROOM_TRIS) g_nac = g_naw = g_room_ntgt = 0;
        g_room_ns = 0;
        return;
    }
    g_room_ntgt = g_room_ovf = 0;
    if (g_room_tick++ % ROOM_EVERY) {   /* nothing kept for this one */
        g_nac = g_naw = 0;
        return;
    }
    const uint64_t t0 = SDL_GetTicksNS();
    int n = 0, nw = 0;
    for (int t = 0; t < g_nac; t++)     /* those drawn into another target (a shadow map, say) out */
        if (g_actgt[t] == shown) {
            if (n != t) memmove(&g_acv[3 * n], &g_acv[3 * t], sizeof *g_acv * 3);
            n++;
        }
    for (int t = 0; t < g_naw; t++)
        if (g_awtgt[t] == shown) {
            if (nw != t) {
                memmove(&g_acw[9 * nw], &g_acw[9 * t], sizeof *g_acw * 9);
                memmove(&g_acl[9 * nw], &g_acl[9 * t], sizeof *g_acl * 9);
            }
            nw++;
        }
    float up[3] = { 0, 1, 0 }, upv[3] = { 0, 1, 0 };   /* world space, and view space */
    if (xf >= 0) {
        const float *u = g_room_upsum[xf], l = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (l > 0 && isfinite(l))
            for (int j = 0; j < 3; j++) up[j] = u[j] / l;
        const float *v = g_room_view[xf];
        for (int j = 0; j < 3; j++) upv[j] = v[j] * up[0] + v[3 + j] * up[1] + v[6 + j] * up[2];
    }
    const int th = room_thread();
    if (th) {                           /* the last estimate done before its buffers are taken */
        SDL_LockMutex(g_room_mu);
        while (g_job_full) SDL_WaitCondition(g_room_cv, g_room_mu);
        SDL_UnlockMutex(g_room_mu);
    }
    bpr_acv *const av = g_job.acv;      /* this frame's buffers to the job, the job's to fill next */
    float *const aw = g_job.acw, *const al = g_job.acl;
    g_job.acv = g_acv, g_job.acw = g_acw, g_job.acl = g_acl;
    g_acv = av, g_acw = aw, g_acl = al;
    g_job.n = n, g_job.nw = nw, g_job.xf = xf >= 0, g_job.gen = gen, g_job.s = 1.0f / upm;
    if (xf >= 0) {
        memcpy(g_job.view, g_room_view[xf], sizeof g_job.view);
        memcpy(g_job.proj, g_room_proj[xf], sizeof g_job.proj);
    }
    memcpy(g_job.up, up, sizeof up);
    memcpy(g_job.upv, upv, sizeof upv);
    g_nac = g_naw = 0;
    g_job.ms = (double)(g_room_ns + SDL_GetTicksNS() - t0) / 1e6;
    g_room_ns = 0;
    if (!th) {
        room_work(&g_job);
        return;
    }
    SDL_LockMutex(g_room_mu);
    g_job_full = 1;
    SDL_BroadcastCondition(g_room_cv);
    SDL_UnlockMutex(g_room_mu);
}

void bpr_backend_anisotropy(int samples) { SDL_SetAtomicInt(&g_aniso, samples < 1 ? 1 : samples > 16 ? 16 : samples); }

static void flush(void);

/* ---- frames kept to draw again (bpr_backend_smooth) ------------------------ */

/* One primitive as gpu_draw got it: its vertices at v[first], its transform
 * xf[xf] (-1 in through mode), and the draw made for it. */
typedef struct {
    int prim, count, first, xf;
    uint32_t rest;
    draw_rec d;
    psp_draw_state st;              /* clut and xf cleared: emit reads the rest */
    int stride;                     /* a plain draw (gpu_draw's, not past the stride): the target's stride; else 0 */
} rec_prim;
/* A frame's primitives, from one present to the next that shows new ones. */
typedef struct {
    rec_prim *p;
    int np, cp;
    psp_vertex *v;
    int nv, cv;
    psp_xform *xf;
    int nxf, cxf;
    uint64_t *key;                  /* per primitive: its name (bpr_prim_key, bpr_prim_key_2d) */
    int *pair;                      /* and the same primitive in the frame before, or -1 */
    int *xy;                        /* and its first vertex, x then y (bpr_pair) */
    unsigned char *mv;              /* and whether it is 2D and moved from its pair (bpr_pair_starts) */
    int ckey, cpair, cxy, cmv;
    int t;                          /* the target shown */
    uint64_t at;                    /* when, SDL_GetTicksNS */
    int ok;                         /* complete, and nothing it names released */
    int whole;                      /* it starts by covering all of t (covers()) */
    SDL_GPUTexture *base;           /* target base_t before the frame's first primitive (take_base) */
    int has_base, base_t;
    int moving;                     /* the camera hook saw a move: its state is in cam */
    unsigned char cam[BPR_CAMERA_STATE];
} frame_rec;

static frame_rec g_rec = { .ok = 1 };           /* being drawn, on the game's thread */
static frame_rec g_shown[2];                    /* the last two shown, [1] the newer: under g_mu */
static double g_period = 1.0 / 60.0;            /* seconds between them, smoothed: under g_mu */
static SDL_Mutex *g_mu;                         /* g_shown, the redraw, releasing what frames name */
static SDL_Mutex *g_pipe_mu;                    /* the pipeline cache */
static uint32_t g_cuts, g_part, g_renewed;     /* frames kept, how many repaint only part, buffers renewed */
static uint32_t g_from_base;                    /* redraws begun from the picture before (redraw) */
/* Buffers kept frames may still name, and the cut they were replaced at (renew()). Game thread. */
typedef struct { SDL_GPUBuffer *buf; uint32_t cut; } retired;
static retired *g_ret;
static int g_nret, g_cret;

/* p with room for `need` elements of `size` (capacity *cap), or NULL. */
static void *grow(void *p, int *cap, int need, size_t size) {
    if (need <= *cap) return p;
    int c = *cap ? *cap : 256;
    while (c < need) c *= 2;
    void *n = realloc(p, (size_t)c * size);
    if (n) *cap = c;
    return n;
}

/* A primitive and the draw made for it, kept in the frame being drawn. stride: see rec_prim. */
static void record(const draw_rec *d, uint32_t rest, int prim, const psp_vertex *v, int count, const psp_draw_state *st,
                   int stride) {
    frame_rec *f = &g_rec;
    if (!g_smooth || !f->ok) return;
    rec_prim *p = grow(f->p, &f->cp, f->np + 1, sizeof *f->p);
    if (p) f->p = p;
    psp_vertex *pv = p ? grow(f->v, &f->cv, f->nv + count, sizeof *f->v) : NULL;
    if (pv) f->v = pv;
    if (!pv) { f->ok = 0; return; }
    int xi = -1;
    if (st->xf) {
        if (f->nxf && !memcmp(&f->xf[f->nxf - 1], st->xf, sizeof *st->xf)) {
            xi = f->nxf - 1;            /* most primitives share the last one's */
        } else {
            psp_xform *px = grow(f->xf, &f->cxf, f->nxf + 1, sizeof *f->xf);
            if (!px) { f->ok = 0; return; }
            f->xf = px;
            f->xf[f->nxf] = *st->xf;
            xi = f->nxf++;
        }
    }
    rec_prim *r = &f->p[f->np++];
    *r = (rec_prim){ prim, count, f->nv, xi, rest, *d, *st, stride };
    r->st.clut = NULL;
    r->st.xf = NULL;
    memcpy(f->v + f->nv, v, (size_t)count * sizeof *v);
    f->nv += count;
}

/* Whether anything was drawn into target t since the last frame was kept. */
static int drawn_into(int t) {
    for (int i = 0; i < g_rec.np; i++)
        if (g_rec.p[i].d.t == t) return 1;
    return 0;
}

static SDL_GPUTexture *make_texture(SDL_GPUTextureFormat fmt, SDL_GPUTextureUsageFlags usage, SDL_GPUSampleCount n,
                                   int rows);

/* Smoothing, before the frame's first primitive into target ti: a copy of its picture,
 * so a frame that paints over only part of what the buffer held (a game that doesn't
 * clear) can be drawn again from it (redraw). The first target drawn has it. Not with
 * MSAA: the samples can't be copied, and such a frame is shown as drawn. */
static void take_base(int ti) {
    frame_rec *f = &g_rec;
    if (!g_smooth || g_msaa > 1 || !f->ok || f->has_base || g_t[ti].fresh || drawn_into(ti)) return;
    if (!f->base) f->base = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                         SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, SDL_GPU_SAMPLECOUNT_1, TH);
    if (!f->base) return;
    flush();                            /* what was drawn into it before comes first */
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) return;
    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
    const SDL_GPUTextureLocation from = { .texture = g_t[ti].tex }, to = { .texture = f->base };
    SDL_CopyGPUTextureToTexture(copy, &from, &to, TW * g_scale, (Uint32)(SDL_min(g_t[ti].rows, TH) * g_scale), 1, false);
    SDL_EndGPUCopyPass(copy);
    SDL_SubmitGPUCommandBuffer(cmd);
    f->has_base = 1;
    f->base_t = ti;
}

/* Whether frame f starts by covering all of target t with colour: its first
 * primitives there are clears or VRAM snapshots, sprites that together span
 * the 480 columns a picture shows. A frame that repaints only part of its
 * buffer is drawn again from the buffer's picture before it (take_base). */
static int covers(const frame_rec *f, int t) {
    unsigned char col[480] = { 0 };
    for (int i = 0; i < f->np; i++) {
        const rec_prim *r = &f->p[i];
        if (r->d.t != t) continue;
        if (r->prim != PSP_PRIM_SPRITES || !(r->d.u.u0[0] & (F_CLEAR | F_COPY)) || ((r->d.pipe >> 12) & 7) != 7 ||
            r->d.sc.x > 0 || r->d.sc.y > 0 || r->d.sc.w < 480 * g_scale || r->d.sc.h < SH * g_scale) break;
        const psp_vertex *v = f->v + r->first;
        for (int k = 0; k + 1 < r->count; k += 2) {
            if (SDL_min(v[k].y, v[k + 1].y) > 0 || SDL_max(v[k].y, v[k + 1].y) < SH * 16) continue;
            /* Columns whose centre, 16 * x + 8, lies within the corners: what sprite() in prims.c draws. */
            const int x0 = SDL_max((SDL_min(v[k].x, v[k + 1].x) + 7) / 16, 0);
            const int x1 = SDL_min((SDL_max(v[k].x, v[k + 1].x) + 8) / 16, 480);
            for (int x = x0; x < x1; x++) col[x] = 1;
        }
    }
    return memchr(col, 0, sizeof col) == NULL;
}

/* The game showed target t: the frame drawn since becomes the newest kept
 * one, paired with the one before, and the older one's memory takes the next.
 * A present with nothing new drawn into t (a game showing a buffer again)
 * keeps the frames as they are; an incomplete frame is kept (as not ok) so
 * recording starts again even if it stopped before reaching t. */
static int cut(int t) {
    frame_rec *f = &g_rec;
    if (t < 0 || (f->ok && !drawn_into(t))) return 0;
    f->t = t;
    f->at = SDL_GetTicksNS();
    f->moving = 0;
    if (g_t[t].rows > TH) f->ok = 0;    /* taller than a redraw's pictures: its draws could copy past them */
    if (f->ok) {
        uint64_t *k = grow(f->key, &f->ckey, f->np, sizeof *f->key);
        if (k) f->key = k;
        int *pr = k ? grow(f->pair, &f->cpair, f->np, sizeof *f->pair) : NULL;
        if (pr) f->pair = pr;
        int *xy = pr ? grow(f->xy, &f->cxy, 2 * f->np, sizeof *f->xy) : NULL;
        if (xy) f->xy = xy;
        unsigned char *mv = xy ? grow(f->mv, &f->cmv, f->np, 1) : NULL;
        if (mv) f->mv = mv;
        if (!mv) f->ok = 0;
    }
    if (f->ok) {
        for (int i = 0; i < f->np; i++) {
            const rec_prim *r = &f->p[i];
            const uint32_t tex = r->st.tex_enable && !r->st.clear ? r->st.tex_addr : 0;    /* as gpu_draw reads it */
            f->key[i] = r->xf >= 0 ? bpr_prim_key(r->st.vaddr, r->prim, r->count)
                                   : bpr_prim_key_2d(r->prim, f->v + r->first, r->count, tex);
            f->xy[2 * i] = f->v[r->first].x;
            f->xy[2 * i + 1] = f->v[r->first].y;
        }
        const frame_rec *a = &g_shown[1];   /* only this thread writes g_shown */
        if (a->ok) bpr_pair(a->key, a->np, f->key, f->np, a->xy, f->xy, f->pair);
        else for (int i = 0; i < f->np; i++) f->pair[i] = -1;
        bpr_pair_starts(f->key, f->np, a->xy, f->xy, a->ok ? a->mv : NULL, f->mv, f->pair);
        f->moving = g_cam_capture && g_cam_capture(f->cam);
        f->whole = covers(f, t);
        g_part += !f->whole;
    }
    g_cuts++;
    SDL_LockMutex(g_mu);
    const double dt = (double)(f->at - g_shown[1].at) / 1e9;
    if (g_shown[1].at && dt > 0.004 && dt < 0.1) g_period += (dt - g_period) * 0.1;
    const frame_rec old = g_shown[0];
    g_shown[0] = g_shown[1];
    g_shown[1] = *f;
    SDL_UnlockMutex(g_mu);
    *f = old;
    f->np = f->nv = f->nxf = 0;
    f->ok = 1;
    f->has_base = 0;
    /* No kept frame names a buffer replaced three cuts ago: the frame being
     * drawn then is older than both shown now. A GPU still reading one is
     * waited for by SDL. */
    int n = 0;
    for (int i = 0; i < g_nret; i++)
        if (g_cuts - g_ret[i].cut >= 3) SDL_ReleaseGPUBuffer(g_dev, g_ret[i].buf);
        else g_ret[n++] = g_ret[i];
    g_nret = n;
    return 1;
}

/* A storage buffer about to be written again (decoded texels, a VRAM
 * snapshot). With smoothing, a kept frame drawn again after the game moved on
 * must still see what it was drawn with, so the new contents go into a new
 * buffer and the old one is released by cut(). Without, old is written in place. */
static SDL_GPUBuffer *renew(SDL_GPUBuffer *old, uint32_t size) {
    if (!g_smooth || !old) return old;
    const SDL_GPUBufferCreateInfo bi = { .usage = TEXEL_USAGE, .size = size };
    SDL_GPUBuffer *b = SDL_CreateGPUBuffer(g_dev, &bi);
    retired *r = b ? grow(g_ret, &g_cret, g_nret + 1, sizeof *g_ret) : NULL;
    if (!r) {                           /* out of memory: in place, as without smoothing */
        if (b) SDL_ReleaseGPUBuffer(g_dev, b);
        return old;
    }
    g_ret = r;
    g_ret[g_nret++] = (retired){ old, g_cuts };
    g_renewed++;
    return b;
}

/* ---- render targets ------------------------------------------------------ */

static SDL_GPUTexture *make_texture(SDL_GPUTextureFormat fmt, SDL_GPUTextureUsageFlags usage, SDL_GPUSampleCount n,
                                   int rows) {
    const SDL_GPUTextureCreateInfo ti = { .type = SDL_GPU_TEXTURETYPE_2D, .format = fmt, .usage = usage,
                                          .width = TW * g_scale, .height = (Uint32)(rows * g_scale),
                                          .layer_count_or_depth = 1, .num_levels = 1, .sample_count = n };
    return SDL_CreateGPUTexture(g_dev, &ti);
}

static int find_target(uint32_t addr) {
    for (int i = 0; i < g_nt; i++)
        if (g_t[i].addr == addr) return i;
    return -1;
}

/* zb's textures, rows tall: its depth buffer, and with MSAA its depth as colour, per sample
 * and resolved. All or none; the ones it had are let go. */
static int zmake(zbuf *zb, int rows) {
    const int ms = g_samples != SDL_GPU_SAMPLECOUNT_1;
    const SDL_GPUTextureUsageFlags zu = ms ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    const int readable = g_zpack && SDL_GPUTextureSupportsFormat(g_dev, ms ? g_zcfmt : g_zfmt, SDL_GPU_TEXTURETYPE_2D,
                                                                 zu | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    const SDL_GPUTextureUsageFlags read = readable ? SDL_GPU_TEXTUREUSAGE_SAMPLER : 0;
    SDL_GPUTexture *tex = make_texture(g_zfmt, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | (ms ? 0 : read), g_samples, rows);
    SDL_GPUTexture *zc = NULL, *zr = NULL;
    if (tex && ms) {
        zc = make_texture(g_zcfmt, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, g_samples, rows);
        zr = make_texture(g_zcfmt, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | read, SDL_GPU_SAMPLECOUNT_1, rows);
        if (!zc || !zr) {
            SDL_ReleaseGPUTexture(g_dev, tex);
            if (zc) SDL_ReleaseGPUTexture(g_dev, zc);
            if (zr) SDL_ReleaseGPUTexture(g_dev, zr);
            return 0;
        }
    }
    if (!tex) return 0;
    /* Released now, not through let_go: no window frame reads them, and let_go's list keeps
     * the pictures it does (SDL waits for the GPU's work). */
    if (zb->tex) SDL_ReleaseGPUTexture(g_dev, zb->tex);
    if (zb->zc) SDL_ReleaseGPUTexture(g_dev, zb->zc);
    if (zb->zr) SDL_ReleaseGPUTexture(g_dev, zb->zr);
    zb->tex = tex;
    zb->zc = zc;
    zb->zr = zr;
    zb->rows = rows;
    zb->readable = readable;
    return 1;
}

static void zsync(zbuf *zb);

static int zbuf_new(uint32_t addr);
static uint64_t g_zuse;                 /* counts zbuf_for's answers: a slot's `used` is its last */

/* Every slot taken: the one asked for longest ago, not address 0's, takes addr, its depth sent
 * back to its own VRAM first. The slot a draw in progress holds was asked for since, so it is not
 * the one. Kept frames may name it: they are dropped. */
static int zbuf_reuse(uint32_t addr) {
    int o = -1;
    for (int i = 0; i < g_nz; i++)
        if (g_z[i].addr && (o < 0 || g_z[i].used < g_z[o].used)) o = i;
    if (o < 0) return 0;
    static int told;
    if (!told) { told = 1; SDL_Log("bpr: more than %d depth buffers: the one used longest ago is reused", MAX_ZBUFS); }
    flush();                            /* queued draws test against it */
    zbuf *zb = &g_z[o];
    if (!g_sw || g_check) {             /* software alone keeps VRAM exact: nothing to send back */
        zsync(zb);
        static int lost;
        if (zb->stale && !lost) { lost = 1; SDL_Log("bpr: depth at 0x%08X not read back before its buffer was reused", zb->addr); }
    }
    zb->addr = addr;
    zb->fresh = 1;
    zb->dirty = addr != 0;              /* from VRAM, as a new one */
    zb->stale = 0;
    zb->zbw = 0;
    zb->h = SH;
    SDL_LockMutex(g_mu);
    g_shown[0].ok = g_shown[1].ok = g_rec.ok = 0;
    SDL_UnlockMutex(g_mu);
    return o;
}

static int zbuf_for(uint32_t addr) {
    int i = 0;
    while (i < g_nz && g_z[i].addr != addr) i++;
    if (i == g_nz && g_nz == MAX_ZBUFS) i = zbuf_reuse(addr);
    else if (i == g_nz) i = zbuf_new(addr);
    if (i >= 0) g_z[i].used = ++g_zuse;
    return i;
}

static int zbuf_new(uint32_t addr) {
    zbuf *zb = &g_z[g_nz];
    *zb = (zbuf){ addr, NULL, 1, addr != 0, 0, NULL, SH };     /* starts as VRAM has it */
    if (!zmake(zb, SH)) return g_nz ? 0 : -1;
    return g_nz++;
}

/* A batch's uploads all land before its draws: a buffer written in place (a texture decoded
 * again, without smoothing) sends the draws queued with its old contents first. */
static void queue_upload(void *data, uint32_t size, SDL_GPUBuffer *buf) {
    int drawn = 0;
    for (int i = 0; i < g_b.nd && !drawn; i++) drawn = g_b.d[i].tex == buf;
    if (drawn || g_nup == MAX_UPLOADS || (g_nup && g_upbytes + size > UPLOAD_BYTES)) flush();
    g_up[g_nup++] = (upload){ data, size, buf };
    g_upbytes += size;
}

static void push(batch *b, void (*full)(void), const draw_rec *proto, uint32_t rest, int n);

/* Guest VRAM as it is now, drawn over the whole target (scaled, nearest):
 * before the GPU draws into a buffer for the first time, and after the CPU
 * wrote it. A draw rather than a copy, so it scales and lands in an MSAA
 * target too. z: any depth buffer (not tested); the next draw's keeps them in one pass. */
static void zfit(zbuf *zb, const target *t);
static void snap_draw(target *t, int z, int x0, int y0, int x1, int y1);
static void snapshot(target *t, int z) {
    /* VRAM over all of it: a movie frame, at the PSP's aspect (wide()), unless it is the target's
     * own picture back (fit) or the CPU copied a picture drawn wide into it this frame. */
    if (!t->grown && (t->wx1 <= t->wx0 || (t->wx0 <= 0 && t->wx1 >= 480 && t->wy0 <= 0 && t->wy1 >= SH)))
        t->wide = g_cpu_wide_bytes * 2 >= (uint64_t)t->stride * SH * (t->fmt == 3 ? 4u : 2u) ? g_cpu_wide_a : 0;
    t->grown = 0;
    vm_flush(t->addr, t->stride * (uint32_t)t->h * (t->fmt == 3 ? 4u : 2u));   /* VRAM as copy-backs left it */
    if (z < 0) return;
    t->gen++;
    zfit(&g_z[z], t);
    take_base((int)(t - g_t));
    /* t->snap is uploaded before a flush's draws: one queued snapshot of t at a time. */
    for (int i = 0; i < g_b.nd; i++)
        if (&g_t[g_b.d[i].t] == t) { flush(); break; }
    if (g_b.nv + 6 > MAX_VERTS || g_b.nd + 1 > MAX_DRAWS) flush();
    uint32_t *px = malloc((size_t)TW * t->h * 4);
    if (!px) return;
    const uint32_t bytes = t->fmt == 3 ? 4u : 2u;
    for (uint32_t y = 0; y < (uint32_t)t->h; y++) {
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
    /* Without software drawing, only what the CPU wrote: the rest of VRAM is stale. */
    const int part = !g_sw && t->wx1 > t->wx0 && t->wy1 > t->wy0;
    const int x0 = part ? t->wx0 : 0, y0 = part ? t->wy0 : 0, x1 = part ? t->wx1 : TW, y1 = part ? t->wy1 : t->h;
    t->wx0 = t->wy0 = t->wx1 = t->wy1 = 0;
    t->dirty = 0;
    t->snap = renew(t->snap, TW * DRAW_ROWS * 4);
    queue_upload(px, TW * (uint32_t)t->h * 4, t->snap);
    snap_draw(t, z, x0, y0, x1, y1);
}

/* t->snap (TW texels a row, t->h rows) drawn over t in x0..x1, y0..y1. */
static void snap_draw(target *t, int z, int x0, int y0, int x1, int y1) {
    psp_vertex c[2];
    memset(c, 0, sizeof c);
    c[0].x = x0 * 16;
    c[0].y = y0 * 16;
    c[0].u = (float)x0;
    c[0].v = (float)y0;
    c[1].x = x1 * 16;
    c[1].y = y1 * 16;
    c[1].u = (float)x1;
    c[1].v = (float)y1;
    psp_draw_state st;
    memset(&st, 0, sizeof st);
    int skipped = 0;
    draw_rec d = { .t = (int)(t - g_t), .z = z, .tex = t->snap, .sc = { 0, 0, TW * g_scale, t->rows * g_scale },
                   .bc = { 1, 1, 1, 1 }, .pipe = 15u << 12, .rows = t->rows };    /* no blend or depth test; writes alpha */
    d.u.u0[0] = F_COPY | F_CLAMPU | F_CLAMPV;
    d.u.u1[0] = TW;
    d.u.u1[1] = (uint32_t)t->h;
    record(&d, 0, PSP_PRIM_SPRITES, c, 2, &st, 0);
    push(&g_b, NULL, &d, 0, bpr_triangles(PSP_PRIM_SPRITES, c, 2, &st, TW, t->rows, g_b.v + g_b.nv, &skipped));
}

/* The guest's depth buffer over the GPU's, as snapshot() does colour: a
 * full-target sprite through ps_depth, depth test ALWAYS, no colour written. */
static void zsnapshot(target *t, int z) {
    zbuf *zb = &g_z[z];
    vm_flush(zb->addr, zb->zbw * (uint32_t)zb->h * 2);
    zfit(zb, t);
    for (int i = 0; i < g_b.nd; i++)
        if (g_b.d[i].z == z) { flush(); break; }
    if (g_b.nv + 6 > MAX_VERTS || g_b.nd + 1 > MAX_DRAWS) flush();
    if (!zb->snap) {                    /* made on first use */
        const SDL_GPUBufferCreateInfo bi = { .usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, .size = TW * DRAW_ROWS * 4 };
        if (!(zb->snap = SDL_CreateGPUBuffer(g_dev, &bi))) return;
    }
    uint32_t *px = malloc((size_t)TW * zb->h * 4);
    if (!px) return;
    for (uint32_t y = 0; y < (uint32_t)zb->h; y++) {
        const uint8_t *row = psp_mem_ptr(zb->addr + y * zb->zbw * 2, zb->zbw * 2);
        for (uint32_t x = 0; x < TW; x++)
            px[y * TW + x] = row && x < zb->zbw ? (uint32_t)row[x * 2] | (uint32_t)row[x * 2 + 1] << 8 : 0;
    }
    zb->dirty = 0;
    zb->stale = 0;                      /* the GPU's depth is VRAM's again */
    zb->snap = renew(zb->snap, TW * DRAW_ROWS * 4);
    queue_upload(px, TW * (uint32_t)zb->h * 4, zb->snap);
    psp_vertex c[2];
    memset(c, 0, sizeof c);
    c[1].x = TW * 16;
    c[1].y = zb->h * 16;
    c[1].u = TW;
    c[1].v = (float)zb->h;
    psp_draw_state st;
    memset(&st, 0, sizeof st);
    int skipped = 0;
    draw_rec d = { .t = (int)(t - g_t), .z = z, .tex = zb->snap, .sc = { 0, 0, TW * g_scale, t->rows * g_scale },
                   .bc = { 1, 1, 1, 1 }, .rows = t->rows,
                   .pipe = 1u << 22 | 1u << 16 | (uint32_t)SDL_GPU_COMPAREOP_ALWAYS << 17 | 1u << 21 };
    d.u.u1[0] = TW;
    record(&d, 0, PSP_PRIM_SPRITES, c, 2, &st, 0);
    push(&g_b, NULL, &d, 0, bpr_triangles(PSP_PRIM_SPRITES, c, 2, &st, TW, t->rows, g_b.v + g_b.nv, &skipped));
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

/* One level of a pack's image as 0xAABBGGRR texels, malloc'd: a PNG through
 * SDL, else DDS, KTX2 or ZIM (image.c). d, n: the file's bytes, or NULL to
 * read them. */
static uint32_t *load_level(int pack, const char *file, const uint8_t *d, size_t n, int level, int *w, int *h) {
    uint8_t *own = NULL;
    if (!d && !(d = own = bpr_pack_read(pack, file, &n))) { SDL_Log("bpr: texture pack: %s: not found, or over %zu MB", file, BPR_PACK_FILE_MAX >> 20); return NULL; }
    uint32_t *px = NULL;
    int told = 0;
    if (n >= 4 && !memcmp(d, "\x89PNG", 4)) {
        /* Checked first: a small file can claim a huge picture, or data that inflates past it. */
        const int fits = level || bpr_png_fits(d, n);
        if (!fits) { SDL_Log("bpr: texture pack: %s: larger than %u pixels, or not a PNG this reads", file, BPR_IMAGE_MAX_PX); told = 1; }
        SDL_Surface *s = level || !fits ? NULL : SDL_LoadPNG_IO(SDL_IOFromConstMem(d, n), true);
        SDL_Surface *c = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_ABGR8888) : NULL;
        if (s) SDL_DestroySurface(s);
        if (c && (px = malloc((size_t)c->w * (size_t)c->h * 4)) != NULL) {
            for (int y = 0; y < c->h; y++)
                memcpy(px + (size_t)y * c->w, (const uint8_t *)c->pixels + y * c->pitch, (size_t)c->w * 4);
            *w = c->w;
            *h = c->h;
        }
        if (c) SDL_DestroySurface(c);
    } else {
        px = bpr_image_decode(d, n, level, w, h);
    }
    if (!px && !level && !told) SDL_Log("bpr: texture pack: %s: not an image this can read (or over %u pixels)", file, BPR_IMAGE_MAX_PX);
    free(own);
    return px;
}

static int lsize(int v, int l) { return v >> l > 0 ? v >> l : 1; }

/* A key's pack images as one GPU buffer, level 0 first, loaded on first use.
 * More levels come from the level-0 file itself (DDS, KTX2) or from the
 * hash_N files, up to the first that is missing or the wrong size. pw x ph:
 * the texture's size over the size its key hashed (a [hashranges] part):
 * level 0 is padded to that much of itself with transparent black, which
 * the texture's wrapping then repeats. */
static void image_budget(void);

/* BPR_PACK_MB in bytes (512 MB by default), 0 for no limit. */
static size_t pack_budget(void) {
    static size_t budget = (size_t)-1;
    if (budget == (size_t)-1) {
        const char *mb = SDL_getenv("BPR_PACK_MB");
        budget = (size_t)(mb ? SDL_atoi(mb) : 512) << 20;
    }
    return budget;
}

static const image *pack_image(int pack, const char *const *files, int nfiles, float pw, float ph) {
    char name[1100];
    SDL_snprintf(name, sizeof name, "%d %s %g %g", pack, files[0], pw, ph);
    image *im = NULL;
    for (int i = 0; i < g_nimg && !im; i++)
        if (strcmp(g_img[i].file, name) == 0) im = &g_img[i];
    if (im && !im->evicted) {           /* loaded, or failed for good */
        im->used = g_frame;
        return im->buf ? im : NULL;
    }
    if (!im) {
        char *nm = SDL_strdup(name);
        im = nm ? realloc(g_img, (size_t)(g_nimg + 1) * sizeof *g_img) : NULL;
        if (!im) { SDL_free(nm); return NULL; }
        g_img = im;
        im = &g_img[g_nimg++];
        *im = (image){ .file = nm };
    }
    im->evicted = 0;
    im->used = g_frame;

    int w0, h0;
    uint32_t *lv[BPR_PACK_LEVELS] = { NULL };
    size_t n;
    uint8_t *d = bpr_pack_read(pack, files[0], &n);          /* read once for all its levels */
    if (!(lv[0] = load_level(pack, files[0], d, n, 0, &w0, &h0))) { free(d); return NULL; }
    const int inside = d ? bpr_image_levels(d, n) : 0;      /* PNG: 0 */
    int nlev = 1;
    const int pad = pw != 1.0f || ph != 1.0f;
    for (; nlev < BPR_PACK_LEVELS; nlev++) {                /* a padded image's levels are padded alike, below */
        int w = 0, h = 0;
        lv[nlev] = inside > 1 ? (nlev < inside ? load_level(pack, files[0], d, n, nlev, &w, &h) : NULL)
                              : (nlev < nfiles ? load_level(pack, files[nlev], NULL, 0, 0, &w, &h) : NULL);
        if (!lv[nlev]) break;
        if (w != lsize(w0, nlev) || h != lsize(h0, nlev)) { free(lv[nlev]); lv[nlev] = NULL; break; }
    }
    free(d);
    const int W = pad ? (int)((float)w0 * pw + 0.5f) : w0, H = pad ? (int)((float)h0 * ph + 0.5f) : h0;
    uint64_t sum = 0;                   /* in 64 bits: a 32-bit size_t could wrap */
    for (int l = 0; l < nlev; l++) sum += (uint64_t)lsize(W, l) * (uint64_t)lsize(H, l);
    /* One image within the budget (and 1 GB however large the budget): one over it fails for good. */
    const size_t most = pack_budget() && pack_budget() < 0x40000000u ? pack_budget() : 0x40000000u;
    if (sum * 4 > most) {
        SDL_Log("bpr: texture pack: %s: %llu MB, over the %zu MB an image may take (BPR_PACK_MB)", files[0],
                (unsigned long long)(sum * 4 >> 20), most >> 20);
        for (int l = 0; l < nlev; l++) free(lv[l]);
        return NULL;
    }
    const size_t total = (size_t)sum;
    uint32_t *px = calloc(total, 4);
    const SDL_GPUBufferCreateInfo bi = { .usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, .size = (uint32_t)(total * 4) };
    im->buf = px ? SDL_CreateGPUBuffer(g_dev, &bi) : NULL;
    if (!im->buf) {                     /* out of memory, maybe for a moment: tried again when the texture is next decoded */
        SDL_Log("bpr: texture pack: %s: no memory for %zu MB: %s", files[0], total * 4 >> 20, px ? SDL_GetError() : "");
        im->evicted = 1;
    }
    if (im->buf) {
        size_t off = 0;
        for (int l = 0; l < nlev; l++) {
            const int lw = lsize(w0, l), lh = lsize(h0, l), stride = lsize(W, l);
            for (int y = 0; y < lh; y++) memcpy(px + off + (size_t)y * stride, lv[l] + (size_t)y * lw, (size_t)lw * 4);
            off += (size_t)stride * (size_t)lsize(H, l);
        }
        im->w = W;
        im->h = H;
        im->nlev = nlev;
        im->bytes = total * 4;
        g_img_bytes += im->bytes;
        queue_upload(px, (uint32_t)(total * 4), im->buf);
    } else {
        free(px);
    }
    for (int l = 0; l < nlev; l++) free(lv[l]);
    if (!im->buf) return NULL;
    image_budget();                     /* never this one: drawn this frame */
    return im;
}

/* Pack images over the budget (BPR_PACK_MB, 512 MB by default, 0 for none): the
 * ones drawn longest ago go, down to three quarters of it, never one drawn this
 * frame or the last; a texture that stood for one finds it again when next drawn,
 * loaded anew. A whole HD pack decoded can take gigabytes, a small GPU far less. */
static void image_budget(void) {
    const size_t budget = pack_budget();
    if (!budget || g_img_bytes <= budget) return;
    for (int k = 0; k < MAX_TEX; k++)   /* drawn through a cached texture, which texture() returns without coming here */
        for (int i = 0; g_tex[k].buf && i < g_nimg; i++)
            if (g_img[i].buf == g_tex[k].buf && g_frame - g_tex[k].checked < g_frame - g_img[i].used) g_img[i].used = g_tex[k].checked;
    flush();                            /* queued draws name these buffers */
    SDL_LockMutex(g_mu);                /* and kept frames */
    while (g_img_bytes > budget / 4 * 3) {
        image *old = NULL;
        for (int i = 0; i < g_nimg; i++)
            if (g_img[i].buf && g_frame - g_img[i].used > 1 && (!old || g_img[i].used < old->used)) old = &g_img[i];
        if (!old) break;
        for (int k = 0; k < MAX_TEX; k++)
            if (g_tex[k].buf == old->buf) { g_tex[k].hash = 0; g_tex[k].checked = g_frame - 1; }   /* looked up again */
        SDL_ReleaseGPUBuffer(g_dev, old->buf);
        old->buf = NULL;
        old->evicted = 1;
        g_img_bytes -= old->bytes;
        g_img_evicted++;
    }
    g_shown[0].ok = g_shown[1].ok = g_rec.ok = 0;   /* they may name a buffer gone */
    SDL_UnlockMutex(g_mu);
}

/* Whether a video was decoded into the texture's address lately. */
static int video_texture(uint32_t addr) {
    addr &= 0x3FFFFFFFu;
    for (int i = 0; i < (int)SDL_arraysize(g_video); i++)
        if (g_video[i].size && g_frame - g_video[i].frame < 4 && addr - (g_video[i].addr & 0x3FFFFFFFu) < g_video[i].size)
            return 1;
    return 0;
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
/* The texture cache half full (a palette fade adds an entry a frame): the textures
 * not drawn in the last TEX_AGE frames go, every one if that frees too little. */
#define TEX_AGE 60
static void evict(int every) {
    static texent old[MAX_TEX];
    int recent = 0;
    for (int k = 0; k < MAX_TEX; k++) recent += g_tex[k].buf && g_frame - g_tex[k].checked < TEX_AGE;
    const int all = every || recent > MAX_TEX / 4;
    flush();                            /* queued draws and uploads name these buffers */
    SDL_LockMutex(g_mu);                /* and kept frames: not while one is drawn again */
    memcpy(old, g_tex, sizeof old);
    memset(g_tex, 0, sizeof g_tex);
    g_ntex = 0;
    for (int k = 0; k < MAX_TEX; k++) {
        const texent *e = &old[k];
        if (e->buf && !all && g_frame - e->checked < TEX_AGE) {   /* kept: open addressing, so placed again */
            uint32_t j = (uint32_t)e->key & (MAX_TEX - 1);
            while (g_tex[j].buf) j = (j + 1) & (MAX_TEX - 1);
            g_tex[j] = *e;
            g_ntex++;
        } else if (e->own) {
            SDL_ReleaseGPUBuffer(g_dev, e->own);    /* pack images stay */
            g_own_bytes -= e->own_size;
        }
    }
    g_shown[0].ok = g_shown[1].ok = g_rec.ok = 0;   /* they may name a buffer gone */
    SDL_UnlockMutex(g_mu);
}

/* Level l of st's texture as a texture of its own, as the software's tex_at_level:
 * a CLUT4 texture with a palette per level takes its level's sixteen entries. */
static psp_draw_state level_state(const psp_draw_state *st, int l) {
    psp_draw_state lv = *st;
    if (l) {
        lv.tex_addr = st->tex_mip_addr[l];
        lv.tex_bw = st->tex_mip_bw[l];
        lv.tex_w = st->tex_mip_w[l];
        lv.tex_h = st->tex_mip_h[l];
        if (st->clut_per_level && st->tex_fmt == PSP_TPSM_T4) lv.clut_add = 16 * l;
    }
    return lv;
}

/* The game's mip levels past 0 the GPU draws, each its own size (the shader's level_of).
 * -1: sizes past what texture() decodes (the software draws them). */
static int gpu_levels(const psp_draw_state *st) {
    if (st->tex_levels <= 0) return 0;
    if (st->tex_levels > 7) return -1;
    for (int l = 1; l <= st->tex_levels; l++)
        if (st->tex_mip_w[l] <= 0 || st->tex_mip_h[l] <= 0 || st->tex_mip_w[l] > 1024 || st->tex_mip_h[l] > 1024)
            return -1;
    return st->tex_levels;
}

static void resolve(target *t);
static void vram_read(uint32_t addr, uint32_t size);
static void sync_older(uint32_t addr, uint32_t size, uint64_t before);
static void take_over(target *t);
static void overdrawn(const target *u);
static void bpr_vram_access(uint32_t addr, uint32_t size, int write);
static int newer_over(uint32_t a, uint64_t seq);

/* The bytes a texture's levels span in guest memory. */
static void tex_span(const psp_draw_state *st, int levels, uint32_t *lo, uint32_t *hi) {
    *lo = vram_addr(st->tex_addr);
    *hi = *lo + tex_bytes(st);
    for (int l = 1; l <= levels; l++) {
        const psp_draw_state lv = level_state(st, l);
        *lo = SDL_min(*lo, vram_addr(lv.tex_addr));
        *hi = SDL_max(*hi, vram_addr(lv.tex_addr) + tex_bytes(&lv));
    }
}

/* A pass of texels.hlsl: pipeline p over x by y thread groups, with uniforms u. */
static void texels_pass(SDL_GPUCommandBuffer *cmd, SDL_GPUComputePipeline *p, const int32_t u[8],
                        const SDL_GPUStorageBufferReadWriteBinding *bb, int nb, SDL_GPUTexture *pic, uint32_t x, uint32_t y) {
    SDL_PushGPUComputeUniformData(cmd, 0, u, 32);
    SDL_GPUComputePass *cp = SDL_BeginGPUComputePass(cmd, NULL, 0, bb, (Uint32)nb);
    SDL_BindGPUComputePipeline(cp, p);
    if (pic) {
        const SDL_GPUTextureSamplerBinding sb = { pic, g_dsamp };
        SDL_BindGPUComputeSamplers(cp, 0, &sb, 1);
    }
    SDL_DispatchGPUCompute(cp, x, y, 1);
    SDL_EndGPUComputePass(cp);
}

/* g_vm: guest VRAM as copy-backs would have left it, on the GPU (texels.hlsl), for what
 * reads a picture the GPU drew without the CPU looking (gpu_texels, gpu_relayout): instead of
 * a copy-back, which waits for the GPU, a target's picture is packed into g_vm as a copy-back
 * writes it, and the pages it lands in are newer there than in guest VRAM (g_vm_newer). Guest
 * VRAM gets those pages (vm_flush) before anything on the CPU side reads or writes there: the
 * order of what lands in VRAM is the copy-backs' own. */
static uint8_t g_vm_newer[VM_PAGES];
static uint32_t g_vm_gen[VM_PAGES];     /* counts what was packed into a page */
static uint64_t g_vm_read;              /* pages read back from g_vm */
static uint64_t g_zpacked;              /* depth buffers packed into g_vm instead of read back */

/* g_vm's pages over addr..addr + size into guest VRAM (under BPR_CHECK, where the software
 * keeps VRAM exact, only let go of: the packs were compared already). */
static void vm_flush(uint32_t addr, uint32_t size) {
    addr = vram_addr(addr);
    if (!g_vm || !size || addr - 0x04000000u >= 0x00200000u) return;
    const uint32_t end = addr + size < 0x04200000u ? addr + size : 0x04200000u;
    uint32_t p0 = (addr - 0x04000000u) / VM_PAGE, p1 = (end - 0x04000000u + VM_PAGE - 1) / VM_PAGE;
    while (p0 < p1 && !g_vm_newer[p0]) p0++;
    while (p1 > p0 && !g_vm_newer[p1 - 1]) p1--;
    if (p0 >= p1) return;
    const uint32_t off = p0 * VM_PAGE, n = (p1 - p0) * VM_PAGE;
    uint8_t *got = g_sw ? NULL : download_buffer(g_vm, off, n);
    for (uint32_t p = p0; p < p1; p++) {
        if (!g_vm_newer[p]) continue;
        if (got) {
            uint8_t *dst = psp_mem_ptr(0x04000000u + p * VM_PAGE, VM_PAGE);
            if (dst) memcpy(dst, got + (p - p0) * VM_PAGE, VM_PAGE);
            g_vm_read++;
        } else if (!g_sw) {
            continue;                   /* not read back: still newer there */
        }
        g_vm_newer[p] = 0;
    }
    free(got);
    tex_written(0x04000000u + off, n);
}

/* The stale targets over lo..hi, after the CPU's writes into them went to the GPU (-1: one
 * can't be packed, and the caller copies back). */
static int vm_targets(uint32_t lo, uint32_t hi, int *over) {
    if (!g_pack || !g_decode || lo - 0x04000000u >= 0x00200000u || hi > 0x04200000u || hi <= lo) return -1;
    int n = 0, dirty = 0;
    for (int i = 0; i < g_nt; i++) {
        const target *t = &g_t[i];
        const uint32_t bytes = t->fmt == 3 ? 4u : 2u;
        if (!t->stale || t->addr >= hi || t->addr + t->stride * (uint32_t)t->h * bytes <= lo) continue;
        if (t->stride % 2 || t->addr % 4 || t->addr - 0x04000000u >= 0x00200000u) return -1;
        dirty |= t->dirty;
        over[n++] = i;
    }
    /* A copy-back takes the CPU's writes into its picture first, from VRAM after the copy-backs
     * before it: with another picture there too, those copy-backs do it. */
    if (dirty && n > 1) return -1;
    for (int k = 0; k < n; k++) {
        target *t = &g_t[over[k]];
        if (t->dirty) snapshot(t, zbuf_for(0));
        if (t->dirty) return -1;        /* the CPU's writes not taken */
    }
    return n;
}

static int vm_newer(uint32_t lo, uint32_t hi) {
    for (uint32_t p = (lo - 0x04000000u) / VM_PAGE; p < (hi - 0x04000000u + VM_PAGE - 1) / VM_PAGE; p++)
        if (g_vm_newer[p]) return 1;
    return 0;
}

/* A command buffer with g_vm current over lo..hi: guest VRAM's bytes where g_vm isn't newer,
 * then the nz depth buffers in zs and the n targets in over packed in, as zsync and copy-backs
 * in that order would write them (no longer stale; under BPR_CHECK compared with the
 * software's VRAM first, as a copy-back is). */
static SDL_GPUCommandBuffer *vm_cmd(uint32_t lo, uint32_t hi, const int *over, int n, const int *zs, int nz) {
    if (!g_vm) {
        const SDL_GPUBufferCreateInfo bi = { .usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE, .size = 0x00200000u };
        if (!(g_vm = SDL_CreateGPUBuffer(g_dev, &bi))) return NULL;
        SDL_memset(g_vm_newer, 0, sizeof g_vm_newer);
    }
    for (int k = 0; k < n; k++) {
        target *t = &g_t[over[k]];
        if (g_check) {
            const int dx0 = t->dx0, dy0 = t->dy0, dx1 = t->dx1, dy1 = t->dy1;
            vram_sync(t);
            t->dx0 = dx0;
            t->dy0 = dy0;
            t->dx1 = dx1;
            t->dy1 = dy1;
        }
        resolve(t);
    }
    for (int k = 0; k < nz; k++)
        if (g_check) {
            zbuf *zb = &g_z[zs[k]];
            zsync(zb);                  /* compared, then packed as it would have been */
            zb->stale = 1;
        }
    flush();                            /* the draws into the pictures first */
    /* Guest bytes for every page a pack lands in as well: a newer page is current all over. */
    uint32_t ulo = lo, uhi = hi;
    for (int k = 0; k < nz; k++) {
        const zbuf *zb = &g_z[zs[k]];
        const uint32_t za = vram_addr(zb->addr), ye = (uint32_t)SDL_min(zb->dy1, zb->h);
        if ((uint32_t)zb->dy0 >= ye) continue;
        ulo = SDL_min(ulo, za + (uint32_t)zb->dy0 * zb->zbw * 2);
        uhi = SDL_max(uhi, SDL_min(za + ye * zb->zbw * 2, 0x04200000u));
    }
    for (int k = 0; k < n; k++) {
        const target *t = &g_t[over[k]];
        const uint32_t rowb = t->stride * (t->fmt == 3 ? 4u : 2u);
        if (t->dy1 <= t->dy0) continue;
        ulo = SDL_min(ulo, t->addr + (uint32_t)t->dy0 * rowb);
        uhi = SDL_max(uhi, SDL_min(t->addr + (uint32_t)t->dy1 * rowb, 0x04200000u));
    }
    const uint32_t p0 = (ulo - 0x04000000u) / VM_PAGE, p1 = (uhi - 0x04000000u + VM_PAGE - 1) / VM_PAGE;
    const SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = (p1 - p0) * VM_PAGE };
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(g_dev, &ti);
    uint8_t *m = tb ? SDL_MapGPUTransferBuffer(g_dev, tb, false) : NULL;
    SDL_GPUCommandBuffer *cmd = m ? SDL_AcquireGPUCommandBuffer(g_dev) : NULL;
    if (!cmd) {
        if (m) SDL_UnmapGPUTransferBuffer(g_dev, tb);
        if (tb) SDL_ReleaseGPUTransferBuffer(g_dev, tb);
        return NULL;
    }
    for (uint32_t p = p0; p < p1; p++) {
        const uint8_t *src = g_vm_newer[p] ? NULL : psp_mem_ptr(0x04000000u + p * VM_PAGE, VM_PAGE);
        if (src) memcpy(m + (p - p0) * VM_PAGE, src, VM_PAGE);
    }
    SDL_UnmapGPUTransferBuffer(g_dev, tb);
    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
    for (uint32_t p = p0; p < p1;) {    /* each run of pages g_vm isn't newer in */
        if (g_vm_newer[p]) { p++; continue; }
        uint32_t q = p;
        while (q < p1 && !g_vm_newer[q]) q++;
        const SDL_GPUTransferBufferLocation from = { tb, (p - p0) * VM_PAGE };
        const SDL_GPUBufferRegion to = { g_vm, p * VM_PAGE, (q - p) * VM_PAGE };
        SDL_UploadToGPUBuffer(copy, &from, &to, false);
        p = q;
    }
    SDL_EndGPUCopyPass(copy);
    SDL_ReleaseGPUTransferBuffer(g_dev, tb);
    const SDL_GPUStorageBufferReadWriteBinding bb = { .buffer = g_vm };
    for (int k = 0; k < nz; k++) {     /* the depth first: older than every picture packed after it */
        zbuf *zb = &g_z[zs[k]];
        const int xe = SDL_min(zb->dx1, (int)zb->zbw), ye = SDL_min(SDL_min(zb->dy1, zb->h), zb->rows);   /* rows: its texture's */
        zb->stale = 0;
        if (ye <= zb->dy0 || xe <= zb->dx0) continue;
        SDL_GPUTexture *from = zb->tex;
        if (zb->zc) {                   /* a multisampled depth buffer can't be read: its resolved copy */
            const SDL_GPUColorTargetInfo ci = { .texture = zb->zc, .load_op = SDL_GPU_LOADOP_LOAD,
                                                .store_op = SDL_GPU_STOREOP_RESOLVE_AND_STORE, .resolve_texture = zb->zr };
            SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &ci, 1, NULL));
            from = zb->zr;
        }
        const uint32_t za = vram_addr(zb->addr) - 0x04000000u;
        const int32_t u[8] = { (int32_t)za, (int32_t)zb->zbw, g_scale, 0x00200000, zb->dx0, zb->dy0, xe, ye };
        texels_pass(cmd, g_zpack, u, &bb, 1, from, (zb->zbw / 2 * (uint32_t)(ye - zb->dy0) + 63) / 64, 1);
        const uint32_t a1 = SDL_min(za + (uint32_t)ye * zb->zbw * 2, 0x00200000u);
        for (uint32_t p = (za + (uint32_t)zb->dy0 * zb->zbw * 2) / VM_PAGE; p < (a1 + VM_PAGE - 1) / VM_PAGE; p++) {
            g_vm_newer[p] = 1;
            g_vm_gen[p]++;
        }
        g_zpacked++;
    }
    for (int k = 0; k < n; k++) {
        target *t = &g_t[over[k]];
        const int32_t xe = t->dx1 < (int)t->stride ? t->dx1 : (int)t->stride;     /* the pixels vram_sync writes */
        t->stale = 0;
        if (t->dy1 <= t->dy0 || xe <= t->dx0) continue;
        overdrawn(t);
        const uint32_t bytes = t->fmt == 3 ? 4u : 2u, rowb = t->stride * bytes;
        const uint32_t words = t->stride * (uint32_t)(t->dy1 - t->dy0) / (4 / bytes);
        const int32_t u[8] = { (int32_t)(t->addr - 0x04000000u), (int32_t)t->stride, t->fmt | g_scale << 4, 0x00200000,
                               t->dx0, t->dy0, xe, t->dy1 };
        texels_pass(cmd, g_pack, u, &bb, 1, t->tex, (words + 63) / 64, 1);
        const uint32_t a0 = t->addr + (uint32_t)t->dy0 * rowb - 0x04000000u;
        const uint32_t a1 = SDL_min(t->addr + (uint32_t)t->dy1 * rowb - 0x04000000u, 0x00200000u);
        for (uint32_t p = a0 / VM_PAGE; p < (a1 + VM_PAGE - 1) / VM_PAGE; p++) {
            g_vm_newer[p] = 1;
            g_vm_gen[p]++;
        }
    }
    return cmd;
}

/* z can be packed into g_vm on the GPU: its texture can be read, and no stale picture or depth
 * buffer older than it lies under it (that one's copy-back, later, would land on top). */
static int zpackable(const zbuf *z) {
    if (!z->readable || z->zbw % 2 || !z->tex || (z->zc && !z->zr)) return 0;
    const uint32_t za = vram_addr(z->addr), ze = za + z->zbw * (uint32_t)z->h * 2;
    for (int i = 0; i < g_nt; i++) {
        const target *t = &g_t[i];
        if (t->stale && t->seq < z->seq && t->addr < ze &&
            t->addr + t->stride * (uint32_t)t->h * (t->fmt == 3 ? 4u : 2u) > za) return 0;
    }
    for (int i = 0; i < g_nz; i++) {
        const zbuf *o = &g_z[i];
        if (o != z && o->stale && o->seq < z->seq && o->addr && vram_addr(o->addr) < ze &&
            vram_addr(o->addr) + o->zbw * (uint32_t)o->h * 2 > za) return 0;
    }
    return 1;
}

/* e->own able to hold size bytes: renewed at its own size when it can (renew keeps the size),
 * else made anew and the old one let go once queued draws and kept frames are done with it.
 * NULL: no memory, e as it was. */
static SDL_GPUBuffer *own_fit(texent *e, uint32_t size) {
    if (e->own && e->own_size >= size) return e->own = renew(e->own, e->own_size);
    const SDL_GPUBufferCreateInfo bi = { .usage = TEXEL_USAGE, .size = size };
    SDL_GPUBuffer *b = SDL_CreateGPUBuffer(g_dev, &bi);
    if (!b) return NULL;
    g_own_bytes += size;
    if (e->own) {                       /* too small: made for fewer texels than an upscaled texture's */
        g_own_bytes -= e->own_size;
        flush();                        /* queued draws and uploads name it */
        SDL_LockMutex(g_mu);            /* and kept frames */
        SDL_ReleaseGPUBuffer(g_dev, e->own);
        g_shown[0].ok = g_shown[1].ok = g_rec.ok = 0;
        SDL_UnlockMutex(g_mu);
    }
    e->own_size = size;
    return e->own = b;
}

/* A worker: jobs one after another, every level through bpr_upscale into one buffer. */
static int SDLCALL up_worker(void *unused) {
    (void)unused;
    SDL_LockMutex(g_up_mu);
    for (;;) {
        while (!g_up_todo && !g_up_quit) SDL_WaitCondition(g_up_cv, g_up_mu);
        if (g_up_quit) break;
        upjob *j = g_up_todo;
        g_up_todo = j->next;
        if (!g_up_todo) g_up_last = NULL;
        SDL_UnlockMutex(g_up_mu);
        uint32_t *big = malloc(j->need), *d = big;
        const uint32_t *from = j->px;
        for (int l = 0; big && l <= j->levels; l++) {
            uint32_t *u = bpr_upscale(from, j->lw[l], j->lh[l], j->up, j->flags);
            if (!u) { free(big); big = NULL; break; }
            const size_t texels = (size_t)j->lw[l] * (size_t)j->lh[l];
            memcpy(d, u, texels * (size_t)(j->up * j->up) * 4);
            free(u);
            from += texels;
            d += texels * (size_t)(j->up * j->up);
        }
        j->out = big;
        SDL_LockMutex(g_up_mu);
        j->next = g_up_done;
        g_up_done = j;
        SDL_AddAtomicInt(&g_up_ndone, 1);
    }
    SDL_UnlockMutex(g_up_mu);
    return 0;
}

/* The workers, made at the first job: a quarter of the cores, 1 to 4. */
static int up_start(void) {
    if (g_up_nth) return 1;
    if (g_up_failed) return 0;
    g_up_quit = 0;
    if (!g_up_mu) g_up_mu = SDL_CreateMutex();
    if (!g_up_cv) g_up_cv = SDL_CreateCondition();
    const int n = g_up_mu && g_up_cv ? SDL_clamp(SDL_GetNumLogicalCPUCores() / 4, 1, 4) : 0;
    for (int i = 0; i < n; i++)
        if ((g_up_th[g_up_nth] = SDL_CreateThread(up_worker, "bpr upscale", NULL)) != NULL) g_up_nth++;
    if (!g_up_nth) { g_up_failed = 1; SDL_Log("bpr: no thread for texture upscaling: %s; off", SDL_GetError()); }
    return g_up_nth > 0;
}

/* st's texels px (size bytes, every level), decoded for e, to a worker at factor up. */
static int up_submit(texent *e, const psp_draw_state *st, int levels, const uint32_t *px, uint32_t size,
                     uint32_t need, int up) {
    if (SDL_GetAtomicInt(&g_up_waiting) >= UP_QUEUE || g_up_bytes + size > UP_QUEUE_BYTES || !up_start()) return 0;
    upjob *j = calloc(1, sizeof *j);
    uint32_t *copy = j ? malloc(size) : NULL;
    if (!copy) { free(j); return 0; }
    memcpy(copy, px, size);
    j->key = e->key;
    j->hash = e->hash;
    j->gen = g_up_gen;
    j->up = up;
    j->flags = (st->tex_clamp_u ? BPR_UP_CLAMP_U : 0) | (st->tex_clamp_v ? BPR_UP_CLAMP_V : 0);
    j->levels = levels;
    for (int l = 0; l <= levels; l++) { j->lw[l] = level_state(st, l).tex_w; j->lh[l] = level_state(st, l).tex_h; }
    j->need = need;
    j->px = copy;
    j->size = size;
    g_up_bytes += size;
    SDL_AddAtomicInt(&g_up_waiting, 1);
    SDL_LockMutex(g_up_mu);
    if (g_up_last) g_up_last->next = j; else g_up_todo = j;
    g_up_last = j;
    SDL_SignalCondition(g_up_cv);
    SDL_UnlockMutex(g_up_mu);
    e->pending = 1;
    return 1;
}

/* The workers' finished jobs into their textures, each whose texture still holds the texels it
 * was filtered from: after a flush, so no draw queued reads them at the old size. At a present
 * (its flush done already), or at a texture lookup 100 ms after the last present (a host that
 * draws several frames a present). */
static void up_install(void) {
    if (!g_up_mu || !SDL_GetAtomicInt(&g_up_ndone)) return;
    flush();
    SDL_LockMutex(g_up_mu);
    upjob *d = g_up_done;
    g_up_done = NULL;
    SDL_SetAtomicInt(&g_up_ndone, 0);
    SDL_UnlockMutex(g_up_mu);
    while (d) {
        upjob *j = d;
        d = d->next;
        SDL_AddAtomicInt(&g_up_waiting, -1);
        g_up_bytes -= j->size;
        uint32_t i = (uint32_t)j->key & (MAX_TEX - 1);
        while (g_tex[i].buf && g_tex[i].key != j->key) i = (i + 1) & (MAX_TEX - 1);
        texent *e = g_tex[i].buf ? &g_tex[i] : NULL;
        if (e) e->pending = 0;
        if (e && j->out && j->gen == g_up_gen && e->hash == j->hash && e->buf == e->own && !e->ctest &&
            e->own_size >= j->need && own_fit(e, j->need)) {    /* made for it at decode: within the budget */
            e->buf = e->own;
            queue_upload(j->out, j->need, e->own);
            j->out = NULL;
            e->up = j->up;
            e->w = j->lw[0] * j->up;
            e->h = j->lh[0] * j->up;
            e->sx = e->sy = (float)j->up;
        }
        free(j->px);
        free(j->out);
        free(j);
    }
}

/* The workers stopped, and their jobs dropped. */
static void up_stop(void) {
    if (!g_up_mu) return;
    SDL_LockMutex(g_up_mu);
    g_up_quit = 1;
    SDL_BroadcastCondition(g_up_cv);
    SDL_UnlockMutex(g_up_mu);
    for (int i = 0; i < g_up_nth; i++) SDL_WaitThread(g_up_th[i], NULL);
    g_up_nth = 0;
    for (upjob *l = g_up_todo; l;) { upjob *n = l->next; free(l->px); free(l); l = n; }
    for (upjob *l = g_up_done; l;) { upjob *n = l->next; free(l->px); free(l->out); free(l); l = n; }
    g_up_todo = g_up_last = g_up_done = NULL;
    SDL_SetAtomicInt(&g_up_waiting, 0);
    SDL_SetAtomicInt(&g_up_ndone, 0);
    g_up_bytes = 0;
}

/* A texture over pictures the GPU drew, or over g_vm's newer pages, decoded on the GPU from
 * g_vm in its own format, which may differ from the pictures' (a game reading a 16-bit
 * picture as 32-bit texels), as the CPU decodes it after copy-backs. 0: not built this way
 * (swizzled, indexed, mip-mapped, outside VRAM, nothing the GPU drew under it), and the caller
 * reads VRAM. */
static int gpu_texels(texent *e, const psp_draw_state *st, uint64_t key) {
    if (st->tex_fmt > 3 || st->tex_swizzle || gpu_levels(st) > 0) return 0;
    const uint32_t a = vram_addr(st->tex_addr), lo = a & ~3u, hi = (a + tex_bytes(st) + 3) & ~3u;
    int over[MAX_TARGETS];
    const int n = vm_targets(lo, hi, over);
    if (n < 0 || (!n && !vm_newer(lo, hi))) return 0;
    /* Depth the GPU wrote there goes into VRAM and the pictures over it: drawn after one of
     * them, it belongs on top, and the caller reads VRAM, which vram_read syncs in draw order. */
    uint64_t oldest = UINT64_MAX;
    for (int k = 0; k < n; k++) oldest = SDL_min(oldest, g_t[over[k]].seq);
    int zs[MAX_ZBUFS], nz = 0, pack[MAX_ZBUFS] = { 0 };
    for (int i = 0; i < g_nz; i++) {
        const zbuf *z = &g_z[i];
        if (!z->stale || !z->addr || vram_addr(z->addr) >= hi || vram_addr(z->addr) + z->zbw * (uint32_t)z->h * 2 <= lo)
            continue;
        if (z->seq >= oldest) return 0;
        pack[i] = zpackable(z) ? 1 : -1;
    }
    for (int i = 0; i < g_nz; i++)      /* first those read back: one may take an older one with it */
        if (pack[i] < 0) zsync(&g_z[i]);
    for (int i = 0; i < g_nz; i++) {
        if (pack[i] <= 0 || !g_z[i].stale) continue;
        int k = nz++;                   /* in draw order, oldest first */
        for (; k > 0 && g_z[zs[k - 1]].seq > g_z[i].seq; k--) zs[k] = zs[k - 1];
        zs[k] = i;
    }
    const uint8_t *guest = psp_mem_ptr(lo, hi - lo);
    if (!guest) return 0;
    uint64_t sig = hash_bytes(key, guest, hi - lo);
    for (int k = 0; k < n; k++) {
        const uint32_t id[2] = { (uint32_t)over[k], g_t[over[k]].gen };
        sig = hash_bytes(sig, (const uint8_t *)id, sizeof id);
    }
    for (uint32_t p = (lo - 0x04000000u) / VM_PAGE; p < (hi - 0x04000000u + VM_PAGE - 1) / VM_PAGE; p++) {
        const uint32_t id[2] = { g_vm_newer[p], g_vm_gen[p] };
        sig = hash_bytes(sig, (const uint8_t *)id, sizeof id);
    }
    if (!nz && e->buf && e->buf == e->own && e->src == sig) return 1;     /* nothing it is built from has changed */
    const uint32_t size = (uint32_t)st->tex_w * (uint32_t)st->tex_h * 4;
    SDL_GPUBuffer *own = own_fit(e, size);
    if (!own) return 0;
    if (!e->key) g_ntex++;
    e->key = key;
    e->own = e->buf = own;
    e->hash = 0;                        /* decoded again when read from guest VRAM */
    e->checked = g_frame - 1;
    e->filter = e->nlev = 0;
    e->w = st->tex_w;
    e->h = st->tex_h;
    e->sx = e->sy = 1.0f;
    e->up = 1;                          /* a picture the GPU drew: drawn at the scale already */
    e->later = 0;
    e->lo = a;
    e->hi = a + tex_bytes(st);
    e->src = 0;
    SDL_GPUCommandBuffer *cmd = vm_cmd(lo, hi, over, n, zs, nz);
    if (!cmd) return 0;
    const SDL_GPUStorageBufferReadWriteBinding bb[2] = { { .buffer = g_vm }, { .buffer = own, .cycle = !g_smooth } };
    const int32_t u[8] = { (int32_t)(a - 0x04000000u), st->tex_bw | st->tex_fmt << 16, st->tex_w | st->tex_h << 16, st->tex_w };
    texels_pass(cmd, g_decode, u, bb, 2, NULL, ((uint32_t)st->tex_w + 7) / 8, ((uint32_t)st->tex_h + 7) / 8);
    SDL_SubmitGPUCommandBuffer(cmd);
    /* what was packed changed the pages' counts: the signature as the next use will see it */
    sig = hash_bytes(key, guest, hi - lo);
    for (uint32_t p = (lo - 0x04000000u) / VM_PAGE; p < (hi - 0x04000000u + VM_PAGE - 1) / VM_PAGE; p++) {
        const uint32_t id[2] = { g_vm_newer[p], g_vm_gen[p] };
        sig = hash_bytes(sig, (const uint8_t *)id, sizeof id);
    }
    e->src = sig;
    g_from_gpu++;
    return 1;
}

/* A target given a new format or stride while its picture is newer than guest VRAM, as games
 * reuse one buffer for passes in different formats: where a copy-back and a snapshot would
 * take the picture through VRAM, it is packed into g_vm and the new layout decoded from there
 * into t->snap, drawn over t. 0: not done, and the caller copies back. */
static int gpu_relayout(target *t, int fmt, uint32_t stride) {
    if (!stride || stride % 2 || stride > TW || t->h <= 0 || t->addr % 4) return 0;
    const uint32_t ob = t->stride * (t->fmt == 3 ? 4u : 2u), nb = stride * (fmt == 3 ? 4u : 2u);
    const uint32_t lo = t->addr, hi = SDL_min(lo + (ob > nb ? ob : nb) * (uint32_t)t->h, 0x04200000u);
    if (!g_pack || !g_decode || lo - 0x04000000u >= 0x00200000u) return 0;
    const int rows = SDL_min(t->h, (int)((hi - lo) / nb));   /* rows past VRAM's end: not there to decode */
    if (rows <= 0) return 0;
    if (t->dirty) snapshot(t, zbuf_for(0));
    const int z = zbuf_for(0);
    if (t->dirty || z < 0 || (!t->stale && !vm_newer(lo, hi))) return 0;
    const int self = (int)(t - g_t);
    take_base(self);
    SDL_GPUCommandBuffer *cmd = vm_cmd(lo, hi, &self, t->stale ? 1 : 0, NULL, 0);   /* the copy-back was of t alone */
    if (!cmd) return 0;
    t->snap = renew(t->snap, TW * DRAW_ROWS * 4);
    const SDL_GPUStorageBufferReadWriteBinding bb[2] = { { .buffer = g_vm }, { .buffer = t->snap, .cycle = !g_smooth } };
    const int32_t u[8] = { (int32_t)(lo - 0x04000000u), (int32_t)stride | fmt << 16, TW | rows << 16, (int32_t)stride };
    texels_pass(cmd, g_decode, u, bb, 2, NULL, TW / 8, ((uint32_t)rows + 7) / 8);
    SDL_SubmitGPUCommandBuffer(cmd);
    t->stride = stride;
    t->fmt = fmt;
    t->wx0 = t->wy0 = t->wx1 = t->wy1 = 0;
    t->gen++;
    zfit(&g_z[z], t);
    snap_draw(t, z, 0, 0, TW, rows);
    g_relaid++;
    return 1;
}

/* A target or depth buffer over lo..hi was drawn in or after draw `at` (the software draws a
 * primitive after its texture is checked): a texture checked then is out of date even where no
 * copy-back called tex_written (the software keeping VRAM exact). */
static int drawn_since(uint32_t lo, uint32_t hi, uint64_t at) {
    const uint32_t size = hi - lo;
    lo = vram_addr(lo);
    hi = lo + size;
    for (int i = 0; i < g_nt; i++) {
        const uint32_t a = vram_addr(g_t[i].addr), len = g_t[i].stride * (uint32_t)g_t[i].h * (g_t[i].fmt == 3 ? 4u : 2u);
        if (g_t[i].seq >= at && lo < a + len && hi > a) return 1;
    }
    for (int i = 0; i < g_nz; i++) {
        const uint32_t a = vram_addr(g_z[i].addr), len = g_z[i].zbw * (uint32_t)g_z[i].h * 2;
        if (g_z[i].addr && g_z[i].seq >= at && lo < a + len && hi > a) return 1;
    }
    return 0;
}

/* The bytes of every texture checked this frame lie within g_chk_lo..g_chk_hi: tex_written,
 * called for every CPU store into VRAM, looks no further for one outside. */
static uint32_t g_chk_lo, g_chk_hi, g_chk_frame = ~0u;

static void checked_now(texent *e) {
    e->checked = g_frame;
    if (e->lo - 0x04000000u >= 0x00200000u) return;     /* not in VRAM: tex_written is told only of VRAM */
    if (g_chk_frame != g_frame) { g_chk_frame = g_frame; g_chk_lo = e->lo; g_chk_hi = e->hi; }
    else { g_chk_lo = SDL_min(g_chk_lo, e->lo); g_chk_hi = SDL_max(g_chk_hi, e->hi); }
}

static const texent *texture(const psp_draw_state *st, int max_v) {
    const int want = g_sw ? 0 : SDL_GetAtomicInt(&g_up_want);  /* the software's VRAM keeps the game's texels */
    if (SDL_GetTicksNS() - g_present_ns > 100000000u) up_install();    /* no present lately */
    if (want != g_upscale) {            /* every texture decoded again at the new factor */
        g_upscale = want;
        g_up_gen++;                     /* jobs at the old factor are dropped as they come back */
        evict(1);
    }
    if (st->tex_fmt > PSP_TPSM_DXT5 || st->tex_w <= 0 || st->tex_h <= 0 || st->tex_bw <= 0 ||
        st->tex_w > 1024 || st->tex_h > 1024) return NULL;
    const int indexed = st->tex_fmt >= PSP_TPSM_T4 && st->tex_fmt <= PSP_TPSM_T32;
    const uint32_t id[7] = {
        st->tex_addr, (uint32_t)st->tex_fmt, (uint32_t)st->tex_w, (uint32_t)st->tex_h, (uint32_t)st->tex_bw,
        (uint32_t)st->tex_swizzle,
        indexed ? (uint32_t)(st->clut_fmt | st->clut_shift << 2 | st->clut_mask << 8 | st->clut_start << 16) : 0u };
    uint64_t key = hash_bytes(0xCBF29CE484222325ull, (const uint8_t *)id, sizeof id);
    const int levels = gpu_levels(st) > 0 ? st->tex_levels : 0;   /* the game's mip levels past 0, decoded with it */
    if (levels) {
        key = hash_bytes(key, (const uint8_t *)st->tex_mip_addr, sizeof st->tex_mip_addr);
        key = hash_bytes(key, (const uint8_t *)st->tex_mip_bw, sizeof st->tex_mip_bw);
        key = hash_bytes(key, (const uint8_t *)st->tex_mip_w, sizeof st->tex_mip_w);
        key = hash_bytes(key, (const uint8_t *)st->tex_mip_h, sizeof st->tex_mip_h);
        key = hash_bytes(key, (const uint8_t *)&st->clut_per_level, sizeof st->clut_per_level);
        key = hash_bytes(key, (const uint8_t *)&levels, sizeof levels);
    }
    /* The palette is part of the key: one texture drawn with two CLUTs in a
     * frame is two decodes. */
    const int clut_n = SDL_clamp(st->clut_max_bytes, 0, 2048);     /* the whole palette: up to 512 32-bit colours */
    if (indexed && st->clut && clut_n) key = hash_bytes(key, st->clut, (uint32_t)clut_n);
    uint32_t lo, hi;
    tex_span(st, levels, &lo, &hi);
    /* Over a buffer the GPU draws into: built on the GPU or read back from its picture, a scaled
     * picture already, whose alpha is the stencil's; not upscaled. */
    int picture = 0;
    for (int k = 0; k < g_nt && !picture; k++) {
        const uint32_t a = vram_addr(g_t[k].addr), len = g_t[k].stride * (uint32_t)g_t[k].h * (g_t[k].fmt == 3 ? 4u : 2u);
        picture = lo < a + len && hi > a;
    }
    if (g_upscale > 1 && !picture) {    /* upscaled, its edges wrap round or not as it is drawn */
        const uint32_t cl = (uint32_t)(st->tex_clamp_u != 0) | (uint32_t)(st->tex_clamp_v != 0) << 1;
        key = hash_bytes(key, (const uint8_t *)&cl, sizeof cl);
    }
    uint32_t i = (uint32_t)key & (MAX_TEX - 1);
    while (g_tex[i].buf && g_tex[i].key != key) i = (i + 1) & (MAX_TEX - 1);   /* at most half full: ends */
    if (!g_tex[i].buf && g_ntex == MAX_TEX / 2) {
        evict(0);
        i = (uint32_t)key & (MAX_TEX - 1);
        while (g_tex[i].buf && g_tex[i].key != key) i = (i + 1) & (MAX_TEX - 1);
    }
    texent *e = &g_tex[i];
    if (st->tex_h == 512 && (bpr_pack_active() || g_dump_dir)) {   /* PPSSPP's UpdateMaxSeenV: re-keyed when the draws reach further */
        int seen = e->seen;
        if (max_v < 0) seen = 512;
        else if (!seen && max_v > 0) seen = max_v > 272 ? max_v : 272;     /* V all 0: still unknown */
        else if (max_v > seen) seen = 512;
        if (seen != e->seen) { e->seen = seen; e->hash = 0; e->checked = g_frame - 1; }    /* this frame too */
    }
    if (gpu_texels(e, st, key)) return e;
    vram_read(lo, hi - lo);             /* a texture over a framebuffer the GPU drew: its picture in VRAM first */
    if (e->buf && e->checked == g_frame && !drawn_since(lo, hi, e->at)) return e;
    e->src = 0;
    const uint32_t n = tex_bytes(st);
    const uint8_t *src = psp_mem_ptr(st->tex_addr, n);
    uint64_t h = hash_bytes(0x84222325CBF29CE4ull, src ? src : (const uint8_t *)"", src ? n : 0);
    e->lo = lo;
    e->hi = hi;
    for (int l = 1; l <= levels; l++) {
        const psp_draw_state lv = level_state(st, l);
        const uint32_t ln = tex_bytes(&lv);
        const uint8_t *ls = psp_mem_ptr(lv.tex_addr, ln);
        h = hash_bytes(h, ls ? ls : (const uint8_t *)"", ls ? ln : 0);
    }
    /* Drawn unfiltered as it kept changing (or the workers were full): to a worker once its texels
     * have held still for 30 frames, decoded again for it. */
    const int upgrade = e->later && g_upscale > 1 && !e->pending && g_frame - e->changed >= 30 &&
                        SDL_GetAtomicInt(&g_up_waiting) < UP_QUEUE;
    if (e->buf && e->hash == h && !upgrade) { checked_now(e); e->at = g_seq; return e; }
    /* Its texels changed within 60 frames of the last decode: a texture the game keeps rewriting,
     * drawn unfiltered until it holds still (a filter every frame would cost too much). */
    const int moving = e->buf && e->hash && e->hash != h && g_frame - e->decoded < 60;
    if (e->hash != h) e->changed = g_frame;
    e->filter = e->nlev = 0;
    e->w = st->tex_w;
    e->h = st->tex_h;
    e->sx = e->sy = 1.0f;
    e->up = 1;
    /* A video's frames are left alone unless a pack says otherwise. */
    bpr_pack_hit hit = { 0 };
    const int keyed = (bpr_pack_active() || g_dump_dir) && bpr_pack_lookup(st, e->seen, video_texture(st->tex_addr), &hit);
    const char *const *files = hit.files;   /* "": the pack leaves it alone, and it isn't dumped */
    e->filter = hit.filter;
    if (files) {
        const image *im = *files[0] ? pack_image(hit.pack, files, hit.nlev, (float)st->tex_w / (float)hit.w,
                                                 (float)st->tex_h / (float)hit.h) : NULL;
        if (im) {                       /* the image spans the texture, padded past a hash range */
            e->later = 0;
            if (!e->key) g_ntex++;
            e->key = key;
            e->hash = h;
            checked_now(e);
            e->at = g_seq;
            e->buf = im->buf;
            e->w = im->w;
            e->h = im->h;
            e->nlev = im->nlev;
            e->sx = (float)im->w / (float)st->tex_w;
            e->sy = (float)im->h / (float)st->tex_h;
            return e;
        }
    }
    uint32_t size = 0;
    for (int l = 0; l <= levels; l++) size += (uint32_t)level_state(st, l).tex_w * (uint32_t)level_state(st, l).tex_h * 4;
    /* bpr_backend_upscale: every level n times larger each way, up to 16 MiB; not a video's frames,
     * a picture, one drawn with a colour test, nor past the cache's memory. Decoded at the game's
     * size, and a worker filters it (up_install); the buffer is made at the upscaled size now, so
     * the result fits. */
    int up = g_upscale > 1 && !g_up_failed && !video_texture(st->tex_addr) && !picture && !e->ctest &&
             size <= (16u << 20) / (uint32_t)(g_upscale * g_upscale) ? g_upscale : 1;
    uint32_t need = size * (uint32_t)(up * up);
    if (up > 1 && g_own_bytes + (need > e->own_size ? need : 0) > UP_BYTES) { up = 1; need = size; }
    const int fresh = !e->own;
    if (!own_fit(e, need)) return NULL;
    if (fresh) {
        if (!e->key) g_ntex++;
        e->key = key;
    }
    e->buf = e->own;
    uint32_t *px = malloc(size);
    if (!px) return NULL;
    uint32_t *o = px;
    psp_mem_vram_quiet(+1);             /* the GE's texel reads, not the CPU's: VRAM is current (vram_read above) */
    for (int l = 0; l <= levels; l++) {     /* the levels one after another, as the shader's level_of */
        const psp_draw_state lv = level_state(st, l);
        for (int y = 0; y < lv.tex_h; y++)
            for (int x = 0; x < lv.tex_w; x++) *o++ = psp_tex_fetch(&lv, x, y);
    }
    psp_mem_vram_quiet(-1);
    e->nlev = levels ? levels + 1 : 0;
    if (keyed && g_dump_dir && !(files && !*files[0])) dump(st, hit.cachekey, hit.hash, px, hit.w, hit.h);
    e->hash = h;                        /* only now: a failed decode is tried again */
    e->later = up > 1 && (moving || !up_submit(e, st, levels, px, size, need, up));
    checked_now(e);
    e->at = g_seq;
    e->decoded = g_frame;
    queue_upload(px, size, e->own);
    return e;
}

/* ---- pipelines ----------------------------------------------------------- */

/* Key: blend on (bit 0), source factor (1-4), destination factor (5-8), op
 * (9-11), colour write mask (12-15), depth test (16), compare (17-20), depth
 * write (21), the depth-copy shader (22). SDL's enums fit those widths. */
static SDL_GPUGraphicsPipeline *make_pipeline(uint32_t key, int timed);
static SDL_GPUGraphicsPipeline *create_pipeline(uint32_t key, uint64_t *dt);
static void pipe_list_add(uint32_t key);

/* Both threads draw: the game's, and the window's redrawn frames. */
static SDL_GPUGraphicsPipeline *pipeline(uint32_t key) {
    SDL_LockMutex(g_pipe_mu);
    SDL_GPUGraphicsPipeline *p = NULL;
    for (int i = 0; i < g_npipes && !p; i++)
        if (g_pipes[i].key == key) p = g_pipes[i].p;
    if (!p && (p = make_pipeline(key, 1)) && g_pipe_record) pipe_list_add(key);
    SDL_UnlockMutex(g_pipe_mu);
    return p;
}

/* Under g_pipe_mu (or in init): made and put in the table; timed for the report unless init's own. */
static SDL_GPUGraphicsPipeline *make_pipeline(uint32_t key, int timed) {
    if (g_npipes == MAX_PIPES) {        /* the draws that need another are left out */
        static int told;
        if (!told) { told = 1; SDL_Log("bpr: more than %d pipelines: draws with new states are not drawn", MAX_PIPES); }
        return NULL;
    }
    uint64_t dt;
    SDL_GPUGraphicsPipeline *p = create_pipeline(key, &dt);
    if (timed) {
        g_pipe_ns += dt;
        if (dt > g_pipe_worst) g_pipe_worst = dt;
    }
    if (p) g_pipes[g_npipes++] = (pipe){ key, p };
    return p;
}

/* Made only: reads nothing that changes after init, so any thread may call it unlocked. */
static SDL_GPUGraphicsPipeline *create_pipeline(uint32_t key, uint64_t *dt) {
    const SDL_GPUVertexBufferDescription vb = { .slot = 0, .pitch = sizeof(bpr_vert),
                                                .input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX };
    const SDL_GPUVertexAttribute va[12] = {
        { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 0 },
        { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 16 },
        { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 32 },
        { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 48 },     /* sw, pq */
        { 4, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT4, 56 },      /* bpr_exact: positions, 1 / area, flags */
        { 5, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT4, 72 },
        { 6, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT4, 88 },      /* colours */
        { 7, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 104 },
        { 8, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 120 },
        { 9, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 136 },
        { 10, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 152 },
        { 11, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 168 },
    };
    SDL_COMPILE_TIME_ASSERT(vert, sizeof(bpr_vert) == 184 && offsetof(bpr_vert, ex) == 56);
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
    /* With MSAA the depth as colour too, where the depth buffer is written. */
    const int zw = (key >> 16) & 1 && (key >> 21) & 1;
    const SDL_GPUColorTargetDescription cts[2] = {
        ct, { .format = g_zcfmt, .blend_state = { .color_write_mask = zw ? SDL_GPU_COLORCOMPONENT_R : 0,
                                                  .enable_color_write_mask = true } } };
    const SDL_GPUGraphicsPipelineCreateInfo pi = {
        .vertex_shader = g_vs,
        .fragment_shader = (key >> 22) & 1 ? g_pz : g_samples != SDL_GPU_SAMPLECOUNT_1 ? g_pm : g_ps,
        .vertex_input_state = { .vertex_buffer_descriptions = &vb, .num_vertex_buffers = 1,
                                .vertex_attributes = va, .num_vertex_attributes = 12 },
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        /* No depth clip: the GE clamps depth to 0..65535 instead. */
        .rasterizer_state = { .fill_mode = SDL_GPU_FILLMODE_FILL, .cull_mode = SDL_GPU_CULLMODE_NONE,
                              .front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE, .enable_depth_clip = false },
        .depth_stencil_state = { .compare_op = (SDL_GPUCompareOp)((key >> 17) & 15),
                                 .enable_depth_test = (key >> 16) & 1, .enable_depth_write = (key >> 21) & 1 },
        .multisample_state = { .sample_count = g_samples },
        .target_info = { .color_target_descriptions = cts, .num_color_targets = g_samples != SDL_GPU_SAMPLECOUNT_1 ? 2 : 1,
                         .depth_stencil_format = g_zfmt, .has_depth_stencil_target = true },
    };
    const uint64_t t0 = SDL_GetTicksNS();
    SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(g_dev, &pi);
    *dt = SDL_GetTicksNS() - t0;
    if (!p) SDL_Log("bpr: pipeline 0x%06X: %s", key, SDL_GetError());
    return p;
}

/* ---- the pipeline list (bpr_backend_pipeline_cache) ----------------------- */

/* A key read back from the list: only values make_pipeline's fields can hold,
 * so a damaged or foreign file can't hand the driver an enum it doesn't know. */
static int pipe_key_ok(uint32_t k) {
    /* 0 is SDL's INVALID: refused where the field is used (SDL's debug mode asserts on it) */
    if (k & 1 && (!((k >> 1) & 15) || !((k >> 5) & 15) || !((k >> 9) & 7))) return 0;
    if ((k >> 16) & 1 && !((k >> 17) & 15)) return 0;
    return !(k >> 23) && ((k >> 1) & 15) <= SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE &&
           ((k >> 5) & 15) <= SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE && ((k >> 9) & 7) <= SDL_GPU_BLENDOP_MAX &&
           ((k >> 17) & 15) <= SDL_GPU_COMPAREOP_ALWAYS;
}

/* Under g_pipe_mu: a pipeline made while drawing, put on the list for the next start. */
static void pipe_list_add(uint32_t key) {
    static int added;
    if (g_nwarm + added >= MAX_WARM) return;    /* full: the next load would leave the rest out */
    for (int i = 0; i < g_nwarm; i++)
        if (g_warm[i] == key) return;           /* listed, and drawn before the thread made it */
    SDL_IOStream *f = SDL_IOFromFile(g_pipe_path, "ab");
    if (!f) return;
    if (SDL_IOprintf(f, "%06X\n", key) == 7) added++;
    SDL_CloseIO(f);
}

/* The list read at init: its keys, checked and without repeats, and the file written
 * again with them alone (a list from another layout, or none, starts afresh). */
static int pipe_list_load(void) {
    g_nwarm = 0;
    size_t n = 0;
    SDL_PathInfo pi;
    /* 128 keys take under 1 KB: a bigger file isn't one of these lists */
    char *t = SDL_GetPathInfo(g_pipe_path, &pi) && pi.type == SDL_PATHTYPE_FILE && pi.size <= 4096 ? SDL_LoadFile(g_pipe_path, &n) : NULL;
    const size_t head = sizeof PIPE_LIST_HEAD - 1;
    if (t && n >= head && !SDL_memcmp(t, PIPE_LIST_HEAD, head) && (n == head || t[head] == '\n' || t[head] == '\r')) {
        for (char *line = t + head; line && *line && g_nwarm < MAX_WARM;) {
            while (*line == '\n' || *line == '\r') line++;
            if (!*line) break;
            /* hex digits alone: strtoul would take spaces (newlines too), signs and 0x */
            uint32_t k = 0;
            int d = 0;
            for (; d < 7 && SDL_isxdigit((unsigned char)line[d]); d++)
                k = k << 4 | (uint32_t)(line[d] <= '9' ? line[d] - '0' : (line[d] | 32) - 'a' + 10);
            const int whole = d >= 1 && d <= 6 && (line[d] == '\n' || line[d] == '\r' || !line[d]);
            int seen = 0;
            for (int i = 0; i < g_nwarm; i++) seen |= g_warm[i] == k;
            if (whole && pipe_key_ok(k) && !seen) g_warm[g_nwarm++] = k;
            line = SDL_strchr(line, '\n');
        }
    }
    SDL_free(t);
    SDL_IOStream *f = SDL_IOFromFile(g_pipe_path, "wb");
    int ok = f && SDL_IOprintf(f, PIPE_LIST_HEAD "\n") == sizeof PIPE_LIST_HEAD;
    for (int i = 0; ok && i < g_nwarm; i++) ok = SDL_IOprintf(f, "%06X\n", g_warm[i]) == 7;
    if (f && !SDL_CloseIO(f)) ok = 0;
    if (!ok) SDL_Log("bpr: pipeline list %s not written: %s", g_pipe_path, SDL_GetError());
    return ok;      /* not written: nothing is added to it this run */
}

/* The start-up thread: the listed pipelines made one at a time, without the lock draws
 * take (held only to look in the table and to put one in), so draws never wait on it;
 * one the game made meanwhile is let go. bpr_shutdown stops it after the one it's on. */
static SDL_Thread *g_pipe_th;
static SDL_AtomicInt g_pipe_stop;
static int SDLCALL pipe_warm(void *unused) {
    (void)unused;
    for (int i = 0; i < g_nwarm && !SDL_GetAtomicInt(&g_pipe_stop); i++) {
        const uint32_t key = g_warm[i];
        int have = 0;
        SDL_LockMutex(g_pipe_mu);
        for (int j = 0; j < g_npipes && !have; j++) have = g_pipes[j].key == key;
        SDL_UnlockMutex(g_pipe_mu);
        if (have) continue;
        uint64_t dt;
        SDL_GPUGraphicsPipeline *p = create_pipeline(key, &dt);
        if (!p) continue;
        SDL_LockMutex(g_pipe_mu);
        g_warm_ns += dt;
        for (int j = 0; j < g_npipes && !have; j++) have = g_pipes[j].key == key;
        if (!have && g_npipes < MAX_PIPES) {
            g_pipes[g_npipes++] = (pipe){ key, p };
            g_warmed++;
            p = NULL;
        }
        SDL_UnlockMutex(g_pipe_mu);
        if (p) SDL_ReleaseGPUGraphicsPipeline(g_dev, p);
    }
    return 0;
}

void bpr_backend_pipeline_cache(const char *path) {
    if (g_dev) return;
    SDL_free(g_pipe_path);
    g_pipe_path = path && *path ? SDL_strdup(path) : NULL;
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
 * destination factor. The doubled source alphas (6, 7) read the shader's
 * alpha, which F_ADOUBLE doubles; the doubled destination alphas (8, 9) are
 * the shader's (F_DREAD, gpu_draw). */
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

/* A factor on a 565 target, which keeps no alpha: the software blends with a
 * destination alpha of 0 there, whatever the GPU target's alpha byte holds. */
static SDL_GPUBlendFactor no_dst_alpha(SDL_GPUBlendFactor f) {
    return f == SDL_GPU_BLENDFACTOR_DST_ALPHA ? SDL_GPU_BLENDFACTOR_ZERO
         : f == SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA ? SDL_GPU_BLENDFACTOR_ONE : f;
}

static const SDL_GPUCompareOp ZFUNC[8] = {
    SDL_GPU_COMPAREOP_NEVER, SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_EQUAL, SDL_GPU_COMPAREOP_NOT_EQUAL,
    SDL_GPU_COMPAREOP_LESS, SDL_GPU_COMPAREOP_LESS_OR_EQUAL, SDL_GPU_COMPAREOP_GREATER,
    SDL_GPU_COMPAREOP_GREATER_OR_EQUAL,
};

/* ---- drawing ------------------------------------------------------------- */

/* A triangle's corners, x / w and y / w: the target's pixels up to scale and offset. One
 * with a corner not finite or far off (a vertex projected far out, a w of 0) is taken as
 * one over the whole target: it overlaps every triangle there, its box the whole target. */
static void tri_xy(const bpr_vert *v, double p[6]) {
    for (int k = 0; k < 3; k++) {
        p[2 * k] = (double)v[k].pos[0] / v[k].pos[3];
        p[2 * k + 1] = (double)v[k].pos[1] / v[k].pos[3];
    }
    for (int i = 0; i < 6; i++)
        if (!(SDL_fabs(p[i]) < 1e4)) {  /* NaN too */
            static const double all[6] = { -1, -1, 3, -1, -1, 3 };
            memcpy(p, all, sizeof all);
            return;
        }
}

/* Whether triangles a and b share pixels: no axis, x, y or an edge's normal,
 * separates them. Touching isn't sharing: the GPU's fill rule gives the pixels
 * on a line both reach to one side. */
static int tris_overlap(const double a[6], const double b[6]) {
    for (int axis = 0; axis < 8; axis++) {
        double nx = axis == 0, ny = axis == 1;
        if (axis >= 2) {
            const double *p = axis < 5 ? a : b;
            const int e = (axis - 2) % 3, f = (e + 1) % 3;
            nx = p[2 * e + 1] - p[2 * f + 1];
            ny = p[2 * f] - p[2 * e];
            if (nx == 0 && ny == 0) continue;
        }
        double a0 = 1e300, a1 = -1e300, b0 = 1e300, b1 = -1e300;
        for (int k = 0; k < 3; k++) {
            const double pa = a[2 * k] * nx + a[2 * k + 1] * ny, pb = b[2 * k] * nx + b[2 * k + 1] * ny;
            a0 = SDL_min(a0, pa); a1 = SDL_max(a1, pa);
            b0 = SDL_min(b0, pb); b1 = SDL_max(b1, pb);
        }
        if (a1 <= b0 || b1 <= a0) return 0;
    }
    return 1;
}

/* One run of an F_DREAD draw: triangles first..first + count, corners in xy: its
 * stencil passes, then the draw, the first copying the box they cover. */
static void add_run(batch *b, const draw_rec *proto, int first, int count, const double (*xy)[6], int n) {
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < 3; k++) {
            x0 = SDL_min(x0, xy[i][2 * k]); x1 = SDL_max(x1, xy[i][2 * k]);
            y0 = SDL_min(y0, xy[i][2 * k + 1]); y1 = SDL_max(y1, xy[i][2 * k + 1]);
        }
    const double w = TW * g_scale * 0.5, h = proto->rows * g_scale * 0.5;     /* x / w and y / w to pixels, a pixel's margin */
    const SDL_Rect *sc = &proto->sc;
    /* Clamped to the scissor before the conversion, so an edge far out can't overflow it. */
    const double sx0 = sc->x, sx1 = sc->x + sc->w, sy0 = sc->y, sy1 = sc->y + sc->h;
    const int bx0 = (int)SDL_clamp(SDL_floor((x0 + 1) * w) - 1, sx0, sx1), bx1 = (int)SDL_clamp(SDL_ceil((x1 + 1) * w) + 1, sx0, sx1);
    const int by0 = (int)SDL_clamp(SDL_floor((1 - y1) * h) - 1, sy0, sy1), by1 = (int)SDL_clamp(SDL_ceil((1 - y0) * h) + 1, sy0, sy1);
    if (bx1 <= bx0 || by1 <= by0) return;     /* outside the scissor */
    draw_rec d = *proto;
    d.first = first;
    d.count = count;
    d.copy = 1;
    d.box = (SDL_Rect){ bx0, by0, bx1 - bx0, by1 - by0 };
    if (proto->pa) { draw_rec r = d; r.pipe = proto->pa; r.u.u0[0] |= F_SFAIL; b->d[b->nd++] = r; d.copy = 0; }
    if (proto->pc) { draw_rec r = d; r.pipe = proto->pc; r.u.u0[0] |= F_SZFAIL; b->d[b->nd++] = r; d.copy = 0; }
    b->d[b->nd++] = d;
    if (b == &g_b) g_dreads++;
}

#define RUN_MAX 64      /* triangles in one run of an F_DREAD draw */

/* An F_DREAD draw reads the target as the draws before left it (draw_all copies
 * it), as each of the software's pixels sees the last: its triangles go in runs
 * that don't overlap themselves, each reading what the runs before drew. */
static void push_dread(batch *b, void (*full)(void), const draw_rec *proto, int n) {
    double xy[RUN_MAX][6];
    int g0 = b->nv, end = b->nv + n, nrun = 0;
    for (int k = g0; ; k += 3) {
        double p[6];
        int close = k >= end || nrun == RUN_MAX;
        if (!close) {
            tri_xy(&b->v[k], p);
            for (int j = 0; j < nrun && !close; j++) close = tris_overlap(xy[j], p);
        }
        if (close && nrun) {
            if (b->nd + 3 > MAX_DRAWS) {    /* the runs so far go now; the rest move to the front */
                b->nv = g0;
                full();
                memmove(b->v, b->v + g0, (size_t)(end - g0) * sizeof *b->v);
                k -= g0;
                end -= g0;
                g0 = 0;
            }
            add_run(b, proto, g0, k - g0, (const double (*)[6])xy, nrun);
            g0 = k;
            nrun = 0;
        }
        if (k >= end) break;
        memcpy(xy[nrun++], p, sizeof p);
    }
    b->nv = end;
}

/* The n vertices just written at b->v + b->nv, as a draw with proto's state:
 * joined to the last draw when that has the same, or followed by a second
 * pass with pipeline `rest` (not 0). `full` sends b, should an F_DREAD draw's
 * runs fill it. */
static void push(batch *b, void (*full)(void), const draw_rec *proto, uint32_t rest, int n) {
    if (!n) return;
    if (proto->u.u0[0] & F_DREAD) {
        push_dread(b, full, proto, n);
        return;
    }
    draw_rec d = *proto;
    d.first = b->nv;
    d.count = n;
    b->nv += n;
    if (rest) {
        draw_rec r = d;
        r.u.u0[0] |= F_REST;
        r.pipe = rest;
        b->d[b->nd++] = d;
        b->d[b->nd++] = r;
        return;
    }
    draw_rec *p = b->nd ? &b->d[b->nd - 1] : NULL;
    if (p && p->first + p->count == d.first && p->t == d.t && p->z == d.z && p->pipe == d.pipe &&
        p->tex == d.tex && !memcmp(&p->u, &d.u, sizeof d.u) && !memcmp(&p->sc, &d.sc, sizeof d.sc) &&
        !memcmp(&p->bc, &d.bc, sizeof d.bc)) {
        p->count += n;                  /* same state: one draw */
        return;
    }
    b->d[b->nd++] = d;
}

/* One primitive into b as triangles, with the draw made for it: the end of
 * gpu_draw, and what a frame drawn again does. `full` sends b when it fills. */
typedef struct {
    batch *b;
    void (*full)(void);
    const draw_rec *d;
    uint32_t rest;
    int prim;
    const psp_draw_state *st;
} emit_ctx;

/* One piece of a triangle primitive or sprites (bpr_split), as triangles. */
static void emit_piece(void *ctx, const psp_vertex *v, int count) {
    const emit_ctx *e = ctx;
    batch *b = e->b;
    if (b->nv + BPR_TRIS_MAX(count) > MAX_VERTS || b->nd + 3 > MAX_DRAWS) e->full();
    int skipped = 0;
    push(b, e->full, e->d, e->rest, bpr_triangles(e->prim, v, count, e->st, TW, e->d->rows, b->v + b->nv, &skipped));
}

static void emit(batch *b, void (*full)(void), const draw_rec *d, uint32_t rest, int prim, const psp_vertex *v,
                 int count, const psp_draw_state *st) {
    const int lines = prim == PSP_PRIM_POINTS || prim == PSP_PRIM_LINES || prim == PSP_PRIM_LINE_STRIP;
    if (!lines) {
        const int fan = count > PIECE && prim == PSP_PRIM_TRIANGLE_FAN;
        psp_vertex *scratch = fan ? malloc(PIECE * sizeof *scratch) : NULL;
        if (fan && !scratch) return;
        emit_ctx c = { b, full, d, rest, prim, st };
        bpr_split(prim, v, count, PIECE, scratch, emit_piece, &c);
        free(scratch);
        return;
    }
    const int pts = prim == PSP_PRIM_POINTS;
    for (int i = 0; pts ? i < count : i + 1 < count; i += prim == PSP_PRIM_LINES ? 2 : 1) {
        if (b->nv + BPR_LINE_MAX > MAX_VERTS || b->nd + 3 > MAX_DRAWS) full();
        /* Drawn larger, a line is one straight quad rather than PSP-sized steps. */
        push(b, full, d, rest, pts ? bpr_line(&v[i], NULL, st, TW, d->rows, b->v + b->nv)
                       : g_scale > 1 ? bpr_line_smooth(&v[i], &v[i + 1], st, TW, d->rows, b->v + b->nv)
                       : bpr_line(&v[i], &v[i + 1], st, TW, d->rows, b->v + b->nv));
    }
}

/* The write mask (PMSKC, PMSKA) as whole channels, SDL's R G B A = 1 2 4 8,
 * judged on the bits the framebuffer keeps; ~0u when a channel is only partly
 * masked, which a colour target's write mask can't do. */
static uint32_t gpu_keep_mask(const psp_draw_state *st) {
    static const int BITS[4][4] = { { 5, 6, 5, 0 }, { 5, 5, 5, 1 }, { 4, 4, 4, 4 }, { 8, 8, 8, 8 } };
    const int *bits = BITS[g_t[g_cur].fmt & 3];
    uint32_t keep = 0;
    for (int c = 0; c < 4; c++) {
        if (!bits[c] || (c == 3 && !(st->clear ? st->clear_alpha : st->stest))) continue;   /* alpha not written */
        const uint32_t m = (st->write_mask >> (8 * c) & 0xFF) >> (8 - bits[c]);
        if (m == (1u << bits[c]) - 1) keep |= 1u << c;
        else if (m) return ~0u;
    }
    return keep;
}

/* A stencil test whose stencil doesn't read the target's: every pixel passes, the pixels
 * drawn keep theirs or take zero or the reference, and those depth fails (if it can) keep
 * theirs. The shader writes the constant as alpha (F_STEST without F_DREAD). */
static int stencil_fixed(const psp_draw_state *st) {
    const int zp = st->sop_zpass & 7, zf = st->sop_zfail & 7;
    const int zfails = st->ztest && st->zaddr && st->zbw > 0 && st->zfunc != 1;   /* as gpu_draw's key tests depth */
    return st->stest_func == 1 && !(zp >= 3 && zp <= 5) && !(zfails && zf >= 1 && zf <= 5);
}

static int src_alpha(uint32_t f) {
    return f == SDL_GPU_BLENDFACTOR_SRC_ALPHA || f == SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA ||
           f == SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE;
}

static void software_one(const psp_vertex *v, int count, const psp_draw_state *st, int x0, int y0, int x1, int y1);
static void written(target *t, int x0, int x1, int y0, int y1);

/* Textures let go of: released a few presents on, when the window, which takes the shown
 * picture without a lock, has moved to the new one. */
#define MAX_DEAD 64     /* 8 targets growing twice, two textures each, with room */
static struct { SDL_GPUTexture *tex; uint32_t frame; } g_dead[MAX_DEAD];
static int g_ndead;

static void let_go(SDL_GPUTexture *tex) {
    if (!tex) return;
    if (g_ndead == MAX_DEAD) {          /* the oldest: long past any window frame */
        SDL_ReleaseGPUTexture(g_dev, g_dead[0].tex);
        memmove(g_dead, g_dead + 1, sizeof g_dead[0] * (MAX_DEAD - 1));
        g_ndead--;
    }
    g_dead[g_ndead].tex = tex;
    g_dead[g_ndead++].frame = g_frame;
}

/* The texture rows for `need`: SH, 512, then DRAW_ROWS; textures grow a step at a time. */
static int rows_for(int need) { return need <= SH ? SH : need <= 512 ? 512 : DRAW_ROWS; }

/* t's textures taller, to cover `need` rows: VRAM gets the GPU's picture first, then the new
 * ones take it from there, as a new target does (scaled up, the picture loses its detail once). */
static void fit(target *t, int need) {
    if (need <= t->rows) return;
    const int rows = rows_for(need);
    flush();
    if (t->stale && (!g_sw || g_check)) vram_sync(t);
    SDL_GPUTexture *tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                       SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                       SDL_GPU_SAMPLECOUNT_1, rows);
    SDL_GPUTexture *ms = t->ms ? make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
                                              g_samples, rows) : NULL;
    if (!tex || (t->ms && !ms)) {       /* kept as it is: what falls past it isn't drawn */
        if (tex) SDL_ReleaseGPUTexture(g_dev, tex);
        if (ms) SDL_ReleaseGPUTexture(g_dev, ms);
        return;
    }
    let_go(t->tex);
    let_go(t->ms);
    t->tex = tex;
    t->ms = ms;
    t->rows = rows;
    t->unresolved = 0;
    t->stale = 0;
    t->dirty = 1;
    t->wx0 = t->wx1 = 0;                /* the next snapshot takes all of VRAM */
    t->grown = 1;                       /* VRAM holds its own picture: drawn wide, it stays wide */
    g_rec.ok = 0;                       /* a kept frame names the old picture */
}

/* zb's textures as tall as t's: its depth goes to VRAM first and comes back from there. */
static void zfit(zbuf *zb, const target *t) {
    if (t->rows <= zb->rows) return;
    flush();
    if (zb->stale && (!g_sw || g_check)) zsync(zb);
    if (!zmake(zb, t->rows)) return;
    zb->stale = 0;
    zb->dirty = 1;
}

/* t drawn down to row rows - 1: the rows past what it covered are VRAM's before its next
 * GPU draw, as a CPU write's are, and its textures grow to hold them. */
static void reach(target *t, int rows) {
    fit(t, rows);
    if (rows <= t->h) return;
    written(t, 0, (int)t->stride, t->h, rows);
    t->h = rows;
}

static psp_vertex *g_wrapv;             /* a primitive moved back a stride (gpu_draw) */
static int g_cwrapv;

static void gpu_draw(int prim, const psp_vertex *v, int count, const psp_draw_state *st) {
    if (g_cur < 0 || count <= 0) return;
    const int lines = prim == PSP_PRIM_POINTS || prim == PSP_PRIM_LINES || prim == PSP_PRIM_LINE_STRIP;
    const int room = lines ? BPR_LINE_MAX : BPR_TRIS_MAX(count < PIECE ? count : PIECE);
    int x0 = st->sc_x0 < 0 ? 0 : st->sc_x0, y0 = st->sc_y0 < 0 ? 0 : st->sc_y0;
    int x1 = st->sc_x1 > DRAW_COLS - 1 ? DRAW_COLS - 1 : st->sc_x1;
    int y1 = st->sc_y1 > DRAW_ROWS - 1 ? DRAW_ROWS - 1 : st->sc_y1;
    if (x1 < x0 || y1 < y0) return;
    /* The lowest row and the rightmost column it can reach, within the scissor: a target covers
     * VRAM that far down, and past its stride a pixel lands in the next rows, as on the PSP. */
    int bottom, right, left;
    bpr_reach(v, count, lines, x0, y0, x1, y1, &left, &right, &bottom);
    const int stride = (int)g_t[g_cur].stride, wrap = right >= stride;
    /* At most DRAW_ROWS: snapshot's buffer and check()'s are that tall. */
    reach(&g_t[g_cur], SDL_min(bottom + 1 + (wrap ? right / stride : 0), DRAW_ROWS));
    /* Nothing is drawn below or right of it: the box a copy-back writes stays within the rows
     * the target covers. */
    x1 = right;
    y1 = wrap ? bottom : SDL_min(bottom, g_t[g_cur].rows - 1);
    if (y1 < y0) return;
    /* Past the stride a pixel lands in the next rows, as on the PSP: x - stride, a row down. The
     * primitive is drawn once for each stride it reaches (k0 to k1), moved back by k strides and
     * k rows down, and cut to the stride (below). Its depth wraps the same way only with the same
     * stride; a vertex behind the eye is clipped from its clip-space position, which the move
     * would miss: those the software draws. So does one as wide as the stride or wider: its
     * copies land on the same bytes, where the software's last row drawn is on top, each
     * triangle's in turn. wx0..wy1: the primitive's own box. */
    if (wrap) x0 = SDL_min(left, x1);
    const int k0 = wrap ? x0 / stride : 0, k1 = wrap ? x1 / stride : 0;
    const int wx0 = x0, wy0 = y0, wx1 = x1, wy1 = y1;
    const int zused = st->zaddr && st->zbw > 0 && (st->clear ? st->clear_depth : st->ztest || st->zwrite);
    int behind = wrap && x1 - x0 >= stride;    /* (with the vertex behind the eye, below) */
    for (int i = 0; wrap && i < count; i++) behind |= v[i].behind;
    if (wrap && !behind && !(zused && st->zbw != stride)) {
        x0 = k0 == k1 ? x0 - k0 * stride : 0;      /* the box drawn into, for copy-backs */
        x1 = k0 == k1 ? x1 - k0 * stride : stride - 1;
        y0 += k0;
        y1 = SDL_min(y1 + k1, g_t[g_cur].rows - 1);
        if (y1 < y0) return;
    }
    /* GE features this path doesn't draw yet: the software draws the
     * primitive into VRAM, which replaces the target before the next GPU draw. */
    const uint32_t keep = gpu_keep_mask(st);
    const texent *te = NULL;
    int max_v = -1;                     /* transformed: the pack hashes all of a 512-tall texture */
    if (st->tex_enable && !st->clear && !st->xf) {
        max_v = 0;                      /* PPSSPP keeps through-mode V as a u16 */
        for (int i = 0; i < count; i++)
            if (v[i].v > (float)max_v) max_v = v[i].v < 65535.0f ? (int)v[i].v : 65535;
    }
    /* What the fixed function can't draw reads the target in the shader (F_DREAD); with MSAA
     * it reads the samples resolved (copy_dst). */
    const int ms = g_samples != SDL_GPU_SAMPLECOUNT_1;
    int soft = 0, dread = keep == ~0u;  /* a write mask keeping part of a channel */
    if (!st->clear) {
        dread |= (st->stest && !stencil_fixed(st)) || (st->logic && st->logic_op != 3);
        /* 2 * Ad or 1 - 2 * Ad: no GPU factor, and the target's alpha can't be doubled in place
         * (565 has none: no_dst_alpha). */
        dread |= st->blend && st->blend_op <= 2 && g_t[g_cur].fmt != 0 &&
                 (st->blend_src == 8 || st->blend_src == 9 || st->blend_dst == 8 || st->blend_dst == 9);
        if (st->tex_enable) {
            soft |= gpu_levels(st) < 0;
        }
    }
    soft |= wrap && (behind || (zused && st->zbw != stride));
    if (soft) {
        software_one(v, count, st, x0, y0, x1, y1);    /* bpr_draw then draws it, into VRAM made current */
        return;
    }
    /* Before this primitive and its snapshots go in; a frame that begins with a clear over
     * all of it needs none (one keeping bits reads what was there). */
    if (!(st->clear && !dread && prim == PSP_PRIM_SPRITES && x0 == 0 && y0 == 0 && x1 >= 479 && y1 >= SH - 1))
        take_base(g_cur);
    if (g_b.nv + room + 12 > MAX_VERTS || g_b.nd + 4 > MAX_DRAWS) flush();    /* + colour and depth snapshots */

    /* What may flush comes first, before this primitive's vertices go in. */
    target *t = &g_t[g_cur];
    const int have_z = st->zaddr && st->zbw > 0;
    const int z = zbuf_for(have_z ? st->zaddr : 0);
    if (z < 0) return;                  /* not drawn: VRAM stays current, a sync would write the empty texture */
    if (!t->stale) { t->dx0 = x0; t->dy0 = y0; t->dx1 = x1 + 1; t->dy1 = y1 + 1; }
    else {
        if (x0 < t->dx0) t->dx0 = x0;
        if (y0 < t->dy0) t->dy0 = y0;
        if (x1 + 1 > t->dx1) t->dx1 = x1 + 1;
        if (y1 + 1 > t->dy1) t->dy1 = y1 + 1;
    }
    t->stale = 1;
    t->seq = ++g_seq;
    t->gen++;
    if (t->dirty) snapshot(t, z);       /* before the software draws this primitive into VRAM */
    if (have_z) g_z[z].zbw = (uint32_t)st->zbw;
    zfit(&g_z[z], t);
    if (dread && t->rows > g_drows) {   /* the copy it reads as tall as t */
        SDL_GPUTexture *dt = (flush(), make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                                     SDL_GPU_SAMPLECOUNT_1, t->rows));
        if (!dt) return;
        if (g_rdtex == g_dtex) g_rdtex = dt;
        let_go(g_dtex);
        g_dtex = dt;
        g_drows = t->rows;
    }
    if (t->h > g_z[z].h) {              /* rows grown into: VRAM's, with what the GPU wrote above them */
        if (g_z[z].stale && (!g_sw || g_check)) zsync(&g_z[z]);
        g_z[z].h = t->h;
        g_z[z].dirty |= !g_z[z].stale || g_sw;     /* VRAM current; with MSAA the GPU's may stay */
    }
    if (g_z[z].dirty) zsnapshot(t, z);
    if (st->tex_enable && !st->clear) {
        te = texture(st, max_v);
        if (!te) g_untextured++;
        if (!t->stale) {                /* the texture took t's picture into VRAM before this primitive */
            t->stale = 1;
            t->seq = g_seq;
            t->gen++;
            t->dx0 = x0;
            t->dy0 = y0;
            t->dx1 = x1 + 1;
            t->dy1 = y1 + 1;
        }
    }
    SDL_GPUBuffer *tex = te ? te->buf : NULL;

    draw_rec d = { .t = g_cur, .z = z, .tex = tex,
                   .sc = { x0 * g_scale, y0 * g_scale, (x1 - x0 + 1) * g_scale, (y1 - y0 + 1) * g_scale },
                   .bc = { 1, 1, 1, 1 }, .rows = t->rows };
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
            if (g_scale > 1 && !te->nlev && video_texture(st->tex_addr)) fl |= F_VIDEO;   /* drawn larger: bicubic */
            /* Drawn larger, a 2D draw that maps the game's texture one texel to one PSP pixel takes
             * the nearest texel: the GE's bilinear filter has nothing to blend there, and between
             * the PSP's pixels it would reach past a sprite's edge into the texels beside it (a
             * font's next glyph, the far side of a tile), a line at every edge. */
            else if (g_scale > 1 && !st->xf && !te->filter && te->buf == te->own &&
                     (g_wide_one || bpr_one_to_one(prim, v, count)))     /* squeezed by wide(): as it was */
                fl |= F_NEAREST;
        }
        if (tex && te->buf == te->own && te->nlev) fl |= F_MIPS;   /* the game's levels */
        if (st->atest) fl |= F_ATEST;
        if (st->fog && st->xf) fl |= F_FOG;
        if (st->ctest && st->ctest_func != 1) {
            fl |= F_CTEST;
            if (tex && te->buf == te->own && !te->ctest) {     /* upscaled texels would miss the exact colours */
                texent *m = (texent *)te;
                m->ctest = 1;
                if (m->up > 1 || m->pending || m->later) m->hash = 0;   /* at the game's texels from the next draw */
            }
            d.u.u4[0] = (uint32_t)st->ctest_func;
            d.u.u4[1] = st->ctest_ref;
            d.u.u4[2] = st->ctest_mask;
        }
        if (blend) {
            static const SDL_GPUBlendOp OP[5] = { SDL_GPU_BLENDOP_ADD, SDL_GPU_BLENDOP_SUBTRACT,
                                                  SDL_GPU_BLENDOP_REVERSE_SUBTRACT, SDL_GPU_BLENDOP_MIN,
                                                  SDL_GPU_BLENDOP_MAX };
            const int s = st->blend_src, dc = st->blend_dst, op = st->blend_op;
            int exact = op < 5;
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
            }
            if (dc >= 10) exact &= fixed_factor(st->blend_dfix, &df, &d.bc, &bc_set);
            else df = ge_factor(dc, 0);
            /* A doubled source alpha as the GPU's source alpha: only one factor reads it (a source
             * factor made in the shader reads none, and min and max read neither). */
            if (dc == 6 || dc == 7 || (!(fl & F_PREMUL) && (s == 6 || s == 7))) fl |= F_ADOUBLE;
            if (t->fmt == 0) { sf = no_dst_alpha(sf); df = no_dst_alpha(df); }
            /* Where the fixed function's sum isn't the software's, the shader blends: absolute
             * difference, two fixed colours, a 16-bit target (each blend cut to its bits before
             * the next reads it), dither the source term can't carry, and two terms the GPU
             * rounds once together where the software rounds each (mul8) -- or one, on a GPU
             * whose blend unit rounds a product otherwise (blend_rounds). */
            const int rounded = (!(fl & F_PREMUL) && sf != SDL_GPU_BLENDFACTOR_ONE && sf != SDL_GPU_BLENDFACTOR_ZERO) +
                                (df != SDL_GPU_BLENDFACTOR_ONE && df != SDL_GPU_BLENDFACTOR_ZERO);
            if (!exact && op != 3 && op != 4) dread = 1;    /* min and max read no factor */
            /* The software's 16-bit cut and dither: not with MSAA, whose edges aren't the software's
             * anyway. Its rounding only at the PSP's size: larger, edges and interpolation aren't the
             * software's pixel for pixel, and a step of rounding isn't worth a read of the target per
             * run. shortcut: a blended picture a game reads back as data above 1x (a CLUT index, a
             * colour key) may be a step off, as with MSAA; read the target there if a game needs it. */
            if (!ms && ((t->fmt != 3 && !g_full) || (st->dither && !g_full && !(fl & F_PREMUL)) ||
                        (g_scale == 1 && op <= 2 && rounded >= (g_blend_rounds ? 2 : 1))))
                dread = 1;
            key |= 1u | (uint32_t)sf << 1 | (uint32_t)df << 5 | (uint32_t)OP[op < 5 ? op : 4] << 9;
        }
    }
    /* A fixed stencil zeroed or replaced where drawn: alpha is the shader's, unless the GPU's
     * blend takes the source alpha as a factor, or (with MSAA) blends on a 16-bit target, which
     * leaves the alpha uncut (no F_QUANT). 565 keeps no stencil. */
    const int zp = st->sop_zpass & 7;
    if (!dread && st->stest && !st->clear && t->fmt != 0 && (zp == 1 || zp == 2)) {
        if ((key & 1) && (src_alpha((key >> 1) & 15) || src_alpha((key >> 5) & 15) || (fl & F_ADOUBLE) ||
                          (t->fmt != 3 && !g_full))) dread = 1;
        else { fl |= F_STEST; key |= 8u << 12; }
    }
    if (dread) {
        /* The shader does all the software's fragment() does after the depth test, the
         * target read (dread()), and writes all four channels as they come out. */
        fl = (fl & ~(F_PREMUL | 15u << F_SRC | F_ADOUBLE)) | F_DREAD | (st->stest && !st->clear ? F_STEST : 0u);
        key = (key & 0x3Fu << 16) | 15u << 12;
    }
    /* Dither is added after the blend. With the source term made in the
     * shader and an add or subtract, adding it to that term is the same sum
     * (reverse subtract takes it negated; a term below 0 gets a second pass,
     * below). Other blends go without. */
    if (!dread) key &= ~(keep << 12);   /* channels the write mask keeps whole */
    if (st->dither && !g_full && (dread || !blend || (fl & F_PREMUL)))
        fl |= F_DITHER | (blend && !dread && st->blend_op == 2 ? F_DNEG : 0u);
    if (st->xf) fl |= F_ZRANGE;
    if (t->fmt != 3 && (dread || !blend) && !g_full) fl |= F_QUANT;     /* full colour keeps 8 bits a channel */
    d.pipe = key;
    if ((key >> 21) & 1 && g_z[z].addr) {     /* depth written: VRAM's is behind in the scissor's box */
        zbuf *zb = &g_z[z];
        if (!zb->stale) { zb->dx0 = x0; zb->dy0 = y0; zb->dx1 = x1 + 1; zb->dy1 = y1 + 1; }
        else {
            zb->dx0 = SDL_min(zb->dx0, x0); zb->dy0 = SDL_min(zb->dy0, y0);
            zb->dx1 = SDL_max(zb->dx1, x1 + 1); zb->dy1 = SDL_max(zb->dy1, y1 + 1);
        }
        zb->stale = 1;
        zb->seq = g_seq;
    }
    d.u.u0[0] = fl;
    d.u.u0[1] = st->tex_env;
    d.u.u0[2] = st->fog_color;
    d.u.u0[3] = (uint32_t)t->fmt;
    d.u.u1[0] = (uint32_t)(te ? te->w : st->tex_w);
    d.u.u1[1] = (uint32_t)(te ? te->h : st->tex_h);
    d.u.u3[0] = te ? te->sx : 1.0f;
    d.u.u3[1] = te ? te->sy : 1.0f;
    d.u.u3[2] = te && te->nlev > 1 ? (float)te->nlev : 1.0f;      /* the shader picks a level */
    d.u.u3[3] = (float)SDL_GetAtomicInt(&g_aniso);
    for (int l = 1; te && l < te->nlev; l++) {  /* past level 0 (u1's): the game's their own sizes, a pack's halving */
        const int game = te->buf == te->own;
        const int up = te->up > 1 ? te->up : 1;     /* bpr_backend_upscale's: every level n times larger */
        d.u.lsz[l - 1] = (uint32_t)(game ? st->tex_mip_w[l] * up : lsize(te->w, l)) |
                         (uint32_t)(game ? st->tex_mip_h[l] * up : lsize(te->h, l)) << 16;
    }
    if (st->tex_enable) {                   /* slope mode, for the shader's slope_sel */
        memcpy(&d.u.u6[0], &st->tex_lod_slope, 4);
        d.u.u6[1] = (uint32_t)st->tex_level_bias;
        d.u.u6[2] = (uint32_t)st->tex_levels;
        d.u.u6[3] = (uint32_t)(st->tex_min_linear != 0) | (uint32_t)(st->tex_mag_linear != 0) << 1 |
                    (uint32_t)(st->tex_mip_linear != 0) << 2;
    }
    /* At the PSP's size without MSAA a pixel is the software's: triangles take its barycentrics. */
    if (g_scale == 1 && g_samples == SDL_GPU_SAMPLECOUNT_1) d.u.u6[3] |= 8u;
    d.u.u1[2] = (uint32_t)(st->atest_func & 7) | (uint32_t)(st->atest_ref & 0xFF) << 8 |
                (uint32_t)(st->atest_mask & 0xFF) << 16;
    d.u.u1[3] = st->blend_sfix;
    for (int i = 0; i < 16; i++) d.u.dith[i] = st->dither_matrix[i];
    d.u.u2[0] = (uint32_t)st->minz;
    d.u.u2[1] = (uint32_t)st->maxz;
    d.u.u2[2] = (uint32_t)g_scale;      /* the dither matrix steps by PSP pixels */
    if (fl & (F_DREAD | F_STEST))
        d.u.u5[1] = (uint32_t)(st->stest_func & 7) | (uint32_t)(st->sop_fail & 7) << 3 | (uint32_t)(st->sop_zfail & 7) << 6 |
                    (uint32_t)(st->sop_zpass & 7) << 9 | (uint32_t)(st->stest_ref & 0xFF) << 16 |
                    (uint32_t)(st->stest_mask & 0xFF) << 24;
    if (dread) {
        if (blend)
            d.u.u5[0] = (uint32_t)(st->blend_src & 15) | (uint32_t)(st->blend_dst & 15) << 4 |
                        (uint32_t)(st->blend_op & 7) << 8 | 1u << 11;
        if (st->logic && st->logic_op != 3 && !st->clear) d.u.u5[0] |= (uint32_t)(st->logic_op & 15) << 12 | 1u << 16;
        /* The bits a pixel keeps: the write mask's, and what the draw doesn't write (the
         * stencil byte without the stencil test; a clear's channels it doesn't name). */
        d.u.u5[2] = st->write_mask | (st->clear ? (st->clear_color ? 0u : 0xFFFFFFu) | (st->clear_alpha && t->fmt ? 0u : 0xFF000000u)
                                                : (st->stest ? 0u : 0xFF000000u));
        d.u.u5[3] = st->blend_dfix;
        /* The passes before the draw for pixels the stencil test fails and those depth fails,
         * when their stencil operation changes something (1-5; 565 keeps no stencil). */
        if ((fl & F_STEST) && t->fmt != 0) {
            static const int NEG[8] = { 1, 0, 3, 2, 7, 6, 5, 4 };
            const int fop = st->sop_fail & 7, zop = st->sop_zfail & 7;
            if (st->stest_func != 1 && fop >= 1 && fop <= 5) d.pa = key & ~(0x3Fu << 16);
            if (((key >> 16) & 1) && st->zfunc != 1 && zop >= 1 && zop <= 5)
                d.pc = (key & ~(0x3Fu << 16)) | 1u << 16 | (uint32_t)ZFUNC[NEG[st->zfunc & 7]] << 17;
        }
    }

    /* A dithered source term below 0 would take the destination down with
     * it; a colour target can't hold that, so a second pass over the same
     * triangles takes off what the first one dropped. */
    uint32_t rest = 0;
    if ((fl & F_DITHER) && blend && !dread && (st->blend_op == 0 || st->blend_op == 2)) {
        uint32_t zk = key & (1u << 16 | 15u << 17);
        if ((key >> 21) & 1) zk = 1u << 16 | (uint32_t)SDL_GPU_COMPAREOP_EQUAL << 17;   /* the first pass's own depth */
        rest = 1u | (uint32_t)SDL_GPU_BLENDFACTOR_ONE << 1 | (uint32_t)SDL_GPU_BLENDFACTOR_ONE << 5 |
               (uint32_t)(st->blend_op == 0 ? SDL_GPU_BLENDOP_REVERSE_SUBTRACT : SDL_GPU_BLENDOP_ADD) << 9 |
               (key & 7u << 12) | zk;      /* the first pass's colour channels, after the write mask */
    }
    if (!wrap) {
        record(&d, rest, prim, v, count, st, stride);
        emit(&g_b, flush, &d, rest, prim, v, count, st);
        return;
    }
    /* Past the stride (above): a copy for each stride reached, cut to it, the dither matrix
     * taken at the pixel's place before the move (u2.w). A kept frame can't move them with a
     * camera, so one with them is not drawn again (bpr_backend_smooth). */
    if (st->xf) g_rec.ok = 0;
    psp_vertex *mv = grow(g_wrapv, &g_cwrapv, count, sizeof *mv);
    if (!mv) return;
    g_wrapv = mv;
    for (int k = k0; k <= k1; k++) {
        const int cx0 = SDL_max(wx0, k * stride) - k * stride, cx1 = SDL_min(wx1, (k + 1) * stride - 1) - k * stride;
        const int cy0 = wy0 + k, cy1 = SDL_min(wy1 + k, t->rows - 1);
        if (cx1 < cx0 || cy1 < cy0) continue;
        draw_rec dk = d;
        dk.sc = (SDL_Rect){ cx0 * g_scale, cy0 * g_scale, (cx1 - cx0 + 1) * g_scale, (cy1 - cy0 + 1) * g_scale };
        dk.u.u2[3] = (uint32_t)(k * stride) | (uint32_t)k << 16;
        for (int i = 0; i < count; i++) {
            mv[i] = v[i];
            mv[i].x -= k * stride * 16;
            mv[i].y += k * 16;
        }
        if (!st->xf) record(&dk, rest, prim, mv, count, st, 0);
        emit(&g_b, flush, &dk, rest, prim, mv, count, st);
    }
}

/* b's vertices, then `nup` uploads, into their buffers. */
static void upload_all(SDL_GPUCommandBuffer *cmd, batch *b, const upload *up, int nup) {
    const uint32_t vbytes = (uint32_t)b->nv * sizeof(bpr_vert);
    uint64_t total = vbytes;            /* queue_upload keeps it near UPLOAD_BYTES, one image at most 1 GB past it */
    for (int i = 0; i < nup; i++) total += up[i].size;
    if (!total) return;
    if (total > 0xFFFFFFFFu) { SDL_Log("bpr: %llu bytes to upload at once", (unsigned long long)total); return; }
    if (total > b->tbsize) {            /* grown, not made afresh each flush; SDL frees the old one once the GPU is done */
        if (b->tb) SDL_ReleaseGPUTransferBuffer(g_dev, b->tb);
        const uint64_t grown = total > (1u << 20) ? total + total / 2 : 1u << 20;
        b->tbsize = total > UPLOAD_BYTES || grown > 0xFFFFFFFFu ? (uint32_t)total : (uint32_t)grown;   /* let go after: no room spare */
        const SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = b->tbsize };
        b->tb = SDL_CreateGPUTransferBuffer(g_dev, &ti);
        if (!b->tb) b->tbsize = 0;
    }
    SDL_GPUTransferBuffer *tb = b->tb;
    uint8_t *p = tb ? SDL_MapGPUTransferBuffer(g_dev, tb, true) : NULL;    /* cycled: one the GPU still reads stays */
    if (p) {
        memcpy(p, b->v, vbytes);
        uint32_t off = vbytes;
        for (int i = 0; i < nup; i++) { memcpy(p + off, up[i].data, up[i].size); off += up[i].size; }
        SDL_UnmapGPUTransferBuffer(g_dev, tb);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        if (vbytes) {
            const SDL_GPUTransferBufferLocation from = { tb, 0 };
            const SDL_GPUBufferRegion to = { b->vbuf, 0, vbytes };
            SDL_UploadToGPUBuffer(copy, &from, &to, true);
        }
        off = vbytes;
        for (int i = 0; i < nup; i++) {
            const SDL_GPUTransferBufferLocation from = { tb, off };
            const SDL_GPUBufferRegion to = { up[i].buf, 0, up[i].size };
            SDL_UploadToGPUBuffer(copy, &from, &to, true);
            off += up[i].size;
        }
        SDL_EndGPUCopyPass(copy);
    } else {
        SDL_Log("bpr: no transfer buffer: %s", SDL_GetError());
    }
}

/* t's pixels in box copied into dst, for the F_DREAD draws after to read. */
static void copy_dst(SDL_GPUCommandBuffer *cmd, target *t, SDL_Rect box, SDL_GPUTexture *dst) {
    /* Cleared first, as the next pass would; with MSAA the samples resolved into the picture,
     * which is what the shader reads (at an edge, their mean). */
    if (t->fresh || t->ms) {
        const SDL_GPUColorTargetInfo ci = {
            .texture = t->ms ? t->ms : t->tex, .load_op = t->fresh ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD,
            .store_op = t->ms ? SDL_GPU_STOREOP_RESOLVE_AND_STORE : SDL_GPU_STOREOP_STORE,
            .resolve_texture = t->ms ? t->tex : NULL };
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &ci, 1, NULL));
        t->fresh = 0;
        t->unresolved = 0;
    }
    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
    const SDL_GPUTextureLocation from = { .texture = t->tex, .x = (Uint32)box.x, .y = (Uint32)box.y },
                                 to = { .texture = dst, .x = (Uint32)box.x, .y = (Uint32)box.y };
    SDL_CopyGPUTextureToTexture(copy, &from, &to, (Uint32)box.w, (Uint32)box.h, 1, false);
    SDL_EndGPUCopyPass(copy);
}

/* b's draws in order, one render pass per run of draws into the same target
 * and depth buffer, ended where an F_DREAD draw copies the target into dst
 * (with MSAA, the samples resolved first); a draw's t and z index tg and zb. */
static void draw_all(SDL_GPUCommandBuffer *cmd, const batch *b, target *tg, zbuf *zb, int resolve_late,
                     SDL_GPUTexture *dst) {
    for (int i = 0; i < b->nd; ) {
        const int t = b->d[i].t, z = b->d[i].z;
        if (b->d[i].copy) copy_dst(cmd, &tg[t], b->d[i].box, dst);
        /* With MSAA a pass keeps the samples for the next; it resolves them into the
         * picture too, unless resolve_late: then that waits for a read (resolve). */
        const int res = tg[t].ms && !resolve_late;
        const SDL_GPUColorTargetInfo ci = {
            .texture = tg[t].ms ? tg[t].ms : tg[t].tex,
            .load_op = tg[t].fresh ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD, .clear_color = { 0, 0, 0, 0 },
            .store_op = res ? SDL_GPU_STOREOP_RESOLVE_AND_STORE : SDL_GPU_STOREOP_STORE,
            .resolve_texture = res ? tg[t].tex : NULL };
        if (tg[t].ms && resolve_late) tg[t].unresolved = 1;
        const SDL_GPUDepthStencilTargetInfo di = {
            .texture = zb[z].tex, .clear_depth = 0.0f,
            .load_op = zb[z].fresh ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD, .store_op = SDL_GPU_STOREOP_STORE,
            .stencil_load_op = SDL_GPU_LOADOP_DONT_CARE, .stencil_store_op = SDL_GPU_STOREOP_DONT_CARE };
        const SDL_GPUColorTargetInfo cz = {     /* MSAA: the depth as colour, beside the picture */
            .texture = zb[z].zc, .load_op = zb[z].fresh ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD,
            .clear_color = { 0, 0, 0, 0 }, .store_op = SDL_GPU_STOREOP_STORE };
        const SDL_GPUColorTargetInfo cs[2] = { ci, cz };
        tg[t].fresh = 0;
        zb[z].fresh = 0;
        SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, cs, zb[z].zc ? 2 : 1, &di);
        const SDL_GPUBufferBinding vb = { b->vbuf, 0 };
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        const SDL_GPUTextureSamplerBinding sb = { dst, g_dsamp };
        SDL_BindGPUFragmentSamplers(pass, 0, &sb, 1);
        uint32_t bound = ~0u;
        const draw_rec *last = NULL;    /* the pass's last draw: what it set stays set */
        for (const int first = i; i < b->nd && b->d[i].t == t && b->d[i].z == z && (i == first || !b->d[i].copy); i++) {
            const draw_rec *d = &b->d[i];
            if (d->pipe != bound) {
                SDL_GPUGraphicsPipeline *p = pipeline(d->pipe);
                if (!p) continue;
                SDL_BindGPUGraphicsPipeline(pass, p);
                bound = d->pipe;
            }
            if (!last || memcmp(&d->sc, &last->sc, sizeof d->sc)) SDL_SetGPUScissor(pass, &d->sc);
            if (!last || memcmp(&d->bc, &last->bc, sizeof d->bc)) SDL_SetGPUBlendConstants(pass, d->bc);
            if (!last || memcmp(&d->u, &last->u, sizeof d->u)) SDL_PushGPUFragmentUniformData(cmd, 0, &d->u, sizeof d->u);
            if (!last || d->tex != last->tex) {
                SDL_GPUBuffer *tex = d->tex ? d->tex : g_dummy;
                SDL_BindGPUFragmentStorageBuffers(pass, 0, &tex, 1);
            }
            SDL_DrawGPUPrimitives(pass, (Uint32)d->count, 1, (Uint32)d->first, 0);
            last = d;
        }
        SDL_EndGPURenderPass(pass);
    }
}

/* Uploads, then the game's draws. */
static void flush(void) {
    if (!g_b.nd && !g_nup) return;
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (cmd) {
        upload_all(cmd, &g_b, g_up, g_nup);
        draw_all(cmd, &g_b, g_t, g_z, 1, g_dtex);
        SDL_SubmitGPUCommandBuffer(cmd);
    } else {
        SDL_Log("bpr: no command buffer: %s", SDL_GetError());
    }
    for (int i = 0; i < g_nup; i++) free(g_up[i].data);
    g_nup = g_b.nv = g_b.nd = 0;
    g_upbytes = 0;
    if (g_b.tbsize > 2 * UPLOAD_BYTES) {   /* grown for one large image: not kept for the session */
        SDL_ReleaseGPUTransferBuffer(g_dev, g_b.tb);
        g_b.tb = NULL;
        g_b.tbsize = 0;
    }
}

/* With MSAA, t's picture from its samples, once, for something about to read it. */
static void resolve(target *t) {
    if (!t->unresolved) return;
    flush();
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) return;
    const SDL_GPUColorTargetInfo ci = { .texture = t->ms, .load_op = SDL_GPU_LOADOP_LOAD,
                                        .store_op = SDL_GPU_STOREOP_RESOLVE_AND_STORE, .resolve_texture = t->tex };
    SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &ci, 1, NULL));
    SDL_SubmitGPUCommandBuffer(cmd);
    t->unresolved = 0;
}

/* ---- a kept frame drawn again ---------------------------------------------- */

static batch g_rb;                  /* the redrawn frame's draws: one thread at a time, under g_mu */
static target g_rt;                 /* what it is drawn into */
static zbuf g_rz;
static psp_vertex *g_rv;            /* a primitive's vertices moved */
static int g_crv;

static SDL_GPUTexture *g_rbase;        /* the picture a redraw starts from, copied in by its first flush */

static void flush_redraw(void) {
    if (!g_rb.nd && !g_rbase) return;
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (cmd) {
        if (g_rbase) {
            SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
            const SDL_GPUTextureLocation from = { .texture = g_rbase }, to = { .texture = g_rt.tex };
            SDL_CopyGPUTextureToTexture(copy, &from, &to, TW * g_scale, TH * g_scale, 1, false);
            SDL_EndGPUCopyPass(copy);
            g_rbase = NULL;
        }
        upload_all(cmd, &g_rb, NULL, 0);
        draw_all(cmd, &g_rb, &g_rt, &g_rz, 0, g_rdtex);
        SDL_SubmitGPUCommandBuffer(cmd);
    }
    g_rb.nv = g_rb.nd = 0;
}

/* Moves at most this far between two frames are drawn in between; more is a cut. */
#define CUT_MOVE 2000.0f
#define CUT_TURN 0.75f

enum { AS_SHOWN, MOVED };

static int g_cam_hits, g_cam_prims;     /* the last redraw: transformed primitives the camera hook moved, of all */

/* Frame b drawn again into g_rt. AS_SHOWN: as it was, every transformed
 * primitive transformed again through its own matrices, so the picture must
 * come out the same. MOVED, t game frames after b was shown: if the camera
 * hook saw a move, the 3D world through the camera it gives for t (no
 * delay); otherwise each primitive between its place in frame a and in b,
 * t of the way (b one frame late), 2D only where it is the same picture moved
 * (bpr_lerp_2d). 2D is drawn as in b during a camera move.
 * Returns 0 when there is nothing to draw. Call with g_mu held. */
static int redraw(const frame_rec *b, const frame_rec *a, int mode, float t) {
    if (!b->ok || !b->np) return 0;
    const int from_base = !b->whole;    /* drawn over the picture before, which then comes first */
    if (from_base && !(b->has_base && b->base_t == b->t)) return 0;
    /* Made on first use, each one again until it exists: draw_all needs all of them. */
    if (!g_rt.tex)
        g_rt.tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, SDL_GPU_SAMPLECOUNT_1, TH);
    if (!g_rt.ms && g_msaa > 1)
        g_rt.ms = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, g_samples, TH);
    if (!g_rz.tex) zmake(&g_rz, TH);
    g_rt.rows = g_rz.rows = TH;
    if (!g_rt.tex || !g_rz.tex || (g_msaa > 1 && !g_rt.ms)) return 0;
    float from[12], to[12], D[12];
    int cam = 0, lerp = 0;
    if (mode == MOVED && b->moving) {
        float inv[12];
        if (g_cam_move && g_cam_move(b->cam, t, from, to) && bpr_mat_inv(from, inv)) {
            bpr_mat_mul(to, inv, D);    /* D: from the view the game drew with to the moved one */
            cam = 1;
        }
    } else if (mode == MOVED) {
        lerp = a && a->ok && a->np;
    }
    const float al = t < 0 ? 0.0f : t > 1 ? 1.0f : t;
    g_rt.fresh = !from_base;
    g_rz.fresh = 1;
    g_rbase = from_base ? b->base : NULL;
    g_from_base += from_base;
    g_rb.nv = g_rb.nd = 0;
    g_cam_hits = g_cam_prims = 0;
    for (int i = 0; i < b->np; i++) {
        const rec_prim *r = &b->p[i];
        if (r->d.t != b->t) continue;
        draw_rec d = r->d;
        d.rows = TH;                    /* into g_rt */
        d.t = d.z = 0;
        psp_draw_state st = r->st;
        const psp_vertex *v = b->v + r->first;
        psp_vertex *nv = grow(g_rv, &g_crv, r->count, sizeof *g_rv);
        if (!nv) return 0;
        g_rv = nv;
        const rec_prim *ra = lerp && b->pair[i] >= 0 ? &a->p[b->pair[i]] : NULL;
        psp_xform xf;
        if (r->xf >= 0) {
            xf = b->xf[r->xf];
            float mv, tn;
            if (cam) {
                bpr_mat_distance(xf.view, from, &mv, &tn);
                g_cam_prims++;
                if (mv < 1.0f && tn < 1e-3f) {      /* drawn with the camera that moves */
                    g_cam_hits++;
                    float m[12];
                    bpr_mat_mul(D, xf.view, m);
                    memcpy(xf.view, m, sizeof m);
                }
            } else if (ra && ra->xf >= 0) {
                const psp_xform *xa = &a->xf[ra->xf];
                float mw, tw;
                bpr_mat_distance(xa->view, xf.view, &mv, &tn);
                bpr_mat_distance(xa->world, xf.world, &mw, &tw);
                if (mv < CUT_MOVE && tn < CUT_TURN && mw < CUT_MOVE && tw < CUT_TURN) {
                    float m[12];
                    bpr_mat_blend(xa->world, xf.world, al, m);
                    memcpy(xf.world, m, sizeof m);
                    bpr_mat_blend(xa->view, xf.view, al, m);
                    memcpy(xf.view, m, sizeof m);
                    for (int k = 0; k < 16; k++) xf.proj[k] = xa->proj[k] + (xf.proj[k] - xa->proj[k]) * al;
                }
            }
            bpr_retransform(&xf, v, r->count, st.fog, nv);
            st.xf = &xf;
            v = nv;
        } else if (ra && ra->xf < 0 && ra->count == r->count && ra->d.tex == r->d.tex &&
                   bpr_lerp_2d(a->v + ra->first, v, r->count, al, nv)) {
            v = nv;                     /* 2D: the same picture, between its places */
        }
        /* A plain draw's box ends where the frame's vertices did: moved, they may reach past it
         * (half a pixel on is a column more). The box for where they are now; copies past the
         * stride and snapshots keep theirs. */
        int box[4];
        if (mode == MOVED && r->stride && bpr_plain_box(v, r->count, r->prim, &st, r->stride, r->d.rows, box))
            d.sc = (SDL_Rect){ box[0] * g_scale, box[1] * g_scale, (box[2] - box[0] + 1) * g_scale,
                               (box[3] - box[1] + 1) * g_scale };
        emit(&g_rb, flush_redraw, &d, r->rest, r->prim, v, r->count, &st);
    }
    flush_redraw();
    return 1;
}

SDL_GPUTexture *bpr_backend_frame(int *scale, float *aspect) {
    SDL_GPUTexture *shown = bpr_backend_picture(scale, aspect);
    if (!g_smooth || !g_mu || !shown) return shown;     /* none: the game shows VRAM the GPU did not draw */
    SDL_LockMutex(g_mu);
    const frame_rec *b = &g_shown[1], *a = &g_shown[0];
    const float t = (float)((double)(SDL_GetTicksNS() - b->at) / 1e9 / g_period);
    /* Only while the game shows the kept frame's buffer. A camera move just
     * ended: b as it is, rather than going back to a. */
    const int ok = g_t[b->t].tex != shown ? 0
                 : a->moving && !b->moving ? redraw(b, NULL, AS_SHOWN, 0) : redraw(b, a, MOVED, t);
    SDL_UnlockMutex(g_mu);
    if (!ok) return shown;
    if (scale) *scale = g_scale;
    return g_rt.tex;
}

/* ---- the check against the software picture ------------------------------ */

static void write_ppm(const char *path, const uint32_t *px, int w, int h, int stride) {
    FILE *f = bpr_fopen(path, "wb");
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

/* The GPU's frame against guest VRAM, which the software drew, over all the
 * target covers (scaled: each scale x scale block's mean against its pixel): the mean absolute difference
 * per channel, and the share of pixels off by more than 8 in any channel.
 * BPR_CHECK_DIR=<folder> saves the first 20 frames that differ (mean above
 * BPR_CHECK_MIN, default 1; from frame BPR_CHECK_FROM on) as PPM pairs, and
 * when scaled the GPU's picture at full size. */
/* A picture's first `rows` rows (TW wide, times the scale) of `bpp` bytes a pixel read back,
 * waiting for the GPU; free() it. A depth buffer only whole (Direct3D 12 copies no less). */
static uint64_t g_dl_ns;            /* time spent in download_bytes: the GPU caught up and read back */
static uint64_t g_zdl_ns, g_dl_frame, g_dl_worst;  /* of it, depth's; the most in one frame (bpr_present) */
static void *download_bytes(SDL_GPUTexture *tex, int rows, int bpp) {
    const Uint64 t0 = SDL_GetTicksNS();
    const int pw = TW * g_scale, ph = rows * g_scale;
    const SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,
                                                 .size = (Uint32)(pw * ph * bpp) };
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(g_dev, &ti);
    SDL_GPUCommandBuffer *cmd = tb ? SDL_AcquireGPUCommandBuffer(g_dev) : NULL;
    uint8_t *px = cmd ? malloc((size_t)pw * ph * bpp) : NULL;
    if (px) {
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        const SDL_GPUTextureRegion from = { .texture = tex, .w = (Uint32)pw, .h = (Uint32)ph, .d = 1 };
        const SDL_GPUTextureTransferInfo to = { .transfer_buffer = tb, .pixels_per_row = (Uint32)pw,
                                                .rows_per_layer = (Uint32)ph };
        SDL_DownloadFromGPUTexture(copy, &from, &to);
        SDL_EndGPUCopyPass(copy);
        SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        if (fence) { SDL_WaitForGPUFences(g_dev, true, &fence, 1); SDL_ReleaseGPUFence(g_dev, fence); }
        const uint8_t *m = SDL_MapGPUTransferBuffer(g_dev, tb, false);
        if (m) {
            memcpy(px, m, (size_t)pw * ph * bpp);
            SDL_UnmapGPUTransferBuffer(g_dev, tb);
        } else {
            free(px);
            px = NULL;
        }
    } else if (cmd) {
        SDL_CancelGPUCommandBuffer(cmd);
    }
    if (tb) SDL_ReleaseGPUTransferBuffer(g_dev, tb);
    g_dl_ns += SDL_GetTicksNS() - t0;
    return px;
}

static uint32_t *download(SDL_GPUTexture *tex, int rows) { return download_bytes(tex, rows, 4); }

uint32_t *bpr_backend_screenshot(int *w, int *h) {
    int sc = 1;
    float a = PSP_ASPECT;
    SDL_GPUTexture *tex = g_dev ? bpr_backend_picture(&sc, &a) : NULL;
    uint32_t *px = tex ? download(tex, SH) : NULL;     /* TW * sc wide: the visible 480 * sc of each row kept */
    if (!px) return NULL;
    const int pw = TW * sc, oh = SH * sc;
    int ow = 480 * sc;
    for (int y = 0; y < oh; y++) {
        SDL_memmove(px + (size_t)y * ow, px + (size_t)y * pw, (size_t)ow * 4);
        for (int x = 0; x < ow; x++) px[(size_t)y * ow + x] |= 0xFF000000u;    /* alpha is the stencil's */
    }
    if (a > PSP_ASPECT + 0.001f) {      /* widescreen: stretched out as the window shows it, linearly */
        const int ww = (int)SDL_lroundf((float)oh * a);
        uint32_t *wp = malloc((size_t)ww * oh * 4);
        if (!wp) { free(px); return NULL; }
        for (int y = 0; y < oh; y++)
            for (int x = 0; x < ww; x++) {
                const float sx = SDL_max(((float)x + 0.5f) * (float)ow / (float)ww - 0.5f, 0.0f);
                const int x0 = SDL_min((int)sx, ow - 1), x1 = SDL_min(x0 + 1, ow - 1);
                const float f = sx - (float)x0;
                const uint32_t c0 = px[(size_t)y * ow + x0], c1 = px[(size_t)y * ow + x1];
                uint32_t c = 0xFF000000u;
                for (int k = 0; k < 24; k += 8)
                    c |= (uint32_t)SDL_lroundf((float)((c0 >> k) & 0xFF) * (1 - f) + (float)((c1 >> k) & 0xFF) * f) << k;
                wp[(size_t)y * ww + x] = c;
            }
        free(px);
        px = wp;
        ow = ww;
    }
    *w = ow;
    *h = oh;
    return px;
}

/* n bytes of buf from off read back, waiting for the GPU; free() it. */
static void *download_buffer(SDL_GPUBuffer *buf, uint32_t off, uint32_t n) {
    const Uint64 t0 = SDL_GetTicksNS();
    const SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = n };
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(g_dev, &ti);
    SDL_GPUCommandBuffer *cmd = tb ? SDL_AcquireGPUCommandBuffer(g_dev) : NULL;
    uint8_t *got = cmd ? malloc(n) : NULL;
    if (got) {
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        const SDL_GPUBufferRegion from = { buf, off, n };
        const SDL_GPUTransferBufferLocation to = { tb, 0 };
        SDL_DownloadFromGPUBuffer(copy, &from, &to);
        SDL_EndGPUCopyPass(copy);
        SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        if (fence) { SDL_WaitForGPUFences(g_dev, true, &fence, 1); SDL_ReleaseGPUFence(g_dev, fence); }
        const uint8_t *m = SDL_MapGPUTransferBuffer(g_dev, tb, false);
        if (m) {
            memcpy(got, m, n);
            SDL_UnmapGPUTransferBuffer(g_dev, tb);
        } else {
            free(got);
            got = NULL;
        }
    } else if (cmd) {
        SDL_CancelGPUCommandBuffer(cmd);
    }
    if (tb) SDL_ReleaseGPUTransferBuffer(g_dev, tb);
    g_dl_ns += SDL_GetTicksNS() - t0;
    return got;
}

static void check(const target *t) {
    static double sum, worst;
    static uint32_t frames, worst_frame, dumps;
    static uint32_t sw[TW * DRAW_ROWS], gq[TW * DRAW_ROWS];
    /* All the target covers: its stride (up to TW) by the rows it was drawn down to. */
    const int sc = g_scale, pw = TW * sc, w = t->stride < TW ? (int)t->stride : TW, h = t->h;
    uint32_t *gpu = download(t->tex, h);
    if (!gpu) return;
    uint64_t ad = 0, off = 0;
    const uint32_t bytes = t->fmt == 3 ? 4u : 2u;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = psp_mem_ptr(t->addr + (uint32_t)y * t->stride * bytes, (uint32_t)w * bytes);
        for (int x = 0; x < w; x++) {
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
            sw[y * w + x] = s;
            gq[y * w + x] = g;
        }
    }
    const double mad = (double)ad / ((double)w * h * 3.0);
    sum += mad;
    frames++;
    if (mad > worst) { worst = mad; worst_frame = g_frame; }
    const char *dir = SDL_getenv("BPR_CHECK_DIR"), *min = SDL_getenv("BPR_CHECK_MIN");
    const char *first = SDL_getenv("BPR_CHECK_FROM");
    if (dir && mad > (min ? SDL_atof(min) : 1.0) && g_frame >= (first ? (uint32_t)SDL_atoi(first) : 0u) && dumps < 20) {
        char path[512];
        snprintf(path, sizeof path, "%s/f%06u_gpu.ppm", dir, g_frame);
        write_ppm(path, gq, w, h, w);
        snprintf(path, sizeof path, "%s/f%06u_sw.ppm", dir, g_frame);
        write_ppm(path, sw, w, h, w);
        if (sc > 1) {                   /* and the picture as drawn */
            snprintf(path, sizeof path, "%s/f%06u_gpu_%dx.ppm", dir, g_frame, sc);
            write_ppm(path, gpu, w * sc, h * sc, pw);
        }
        dumps++;
    }
    free(gpu);
    if (frames % 120 == 0 || mad > 4.0)
        fprintf(stderr, "bpr check: frame %u mad %.3f (%.2f%% of pixels off by >8); %u frames mean %.3f, "
                "worst %.3f at %u\n", g_frame, mad, 100.0 * (double)off / ((double)w * h), frames,
                sum / frames, worst, worst_frame);
}

/* Mean absolute difference per channel of two pictures' 480 x 272 (times the scale) corners. */
static double picture_mad(const uint32_t *a, const uint32_t *b) {
    const int pw = TW * g_scale, w = 480 * g_scale, h = SH * g_scale;
    uint64_t ad = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            for (int c = 0; c < 24; c += 8)
                ad += (uint64_t)abs((int)((a[y * pw + x] >> c) & 0xFF) - (int)((b[y * pw + x] >> c) & 0xFF));
    return (double)ad / ((double)w * h * 3.0);
}

static int g_redraw_check;

/* BPR_REDRAW_CHECK=1: every shown frame drawn again as it was must match the
 * game's picture (mean 0). `ahead`: a frame the camera hook moved on, drawn
 * for t = 1, against the game's next one, which it should be close to (the
 * 3D world; 2D stays as it was). BPR_REDRAW_DIR=<folder> saves, from frame
 * BPR_CHECK_FROM on, 40 frames as the game drew them (fNNNNNN_game.ppm) and
 * as drawn half a frame later (_half: the camera moved on, or half way from
 * the frame before). */
/* A redraw for the checks, read back: into a texture of its own, so the window, which
 * shows g_rt's, never shows one. Under g_mu. */
static uint32_t *redraw_read(const frame_rec *b, const frame_rec *a, int mode, float t) {
    static SDL_GPUTexture *own;
    if (!own) own = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                 SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, SDL_GPU_SAMPLECOUNT_1, TH);
    if (!own) return NULL;
    SDL_GPUTexture *shown = g_rt.tex;
    g_rt.tex = own;
    uint32_t *px = redraw(b, a, mode, t) ? download(own, SH) : NULL;
    g_rt.tex = shown;
    return px;
}

static void redraw_check(const target *t, int ahead) {
    static double sum_same, worst_same, sum_ahead;
    static uint32_t n_same, n_ahead, dumps;
    uint32_t *game = download(t->tex, SH);
    if (!game) return;
    /* g_mu until read back: the window's redraws go to the same g_rt and g_cam_hits. */
    SDL_LockMutex(g_mu);
    uint32_t *again = redraw_read(&g_shown[1], NULL, ahead ? MOVED : AS_SHOWN, ahead ? 1.0f : 0.0f);
    const int hits = g_cam_hits, prims = g_cam_prims;
    SDL_UnlockMutex(g_mu);
    if (again) {
        const double mad = picture_mad(game, again);
        if (ahead) {
            sum_ahead += mad;
            n_ahead++;
            fprintf(stderr, "bpr redraw: frame %u: the camera moved on a frame (%d of %d primitives), "
                    "against the game's next: mad %.3f\n", g_frame, hits, prims, mad);
        } else {
            sum_same += mad;
            n_same++;
            if (mad > worst_same) worst_same = mad;
            if (mad > 0 || n_same % 120 == 0)
                fprintf(stderr, "bpr redraw: frame %u drawn again: mad %.4f; %u frames mean %.4f, worst %.4f; "
                        "camera moved on %u frames, mean %.3f\n", g_frame, mad, n_same, sum_same / n_same,
                        worst_same, n_ahead, n_ahead ? sum_ahead / n_ahead : 0.0);
        }
    }
    free(again);
    const char *dir = SDL_getenv("BPR_REDRAW_DIR"), *first = SDL_getenv("BPR_CHECK_FROM");
    if (!ahead && dir && g_frame >= (first ? (uint32_t)SDL_atoi(first) : 0u) && dumps < 40) {
        char path[512];
        const int pw = TW * g_scale;
        snprintf(path, sizeof path, "%s/f%06u_game.ppm", dir, g_frame);
        write_ppm(path, game, 480 * g_scale, SH * g_scale, pw);
        SDL_LockMutex(g_mu);
        uint32_t *half = redraw_read(&g_shown[1], &g_shown[0], MOVED, 0.5f);
        SDL_UnlockMutex(g_mu);
        if (half) {
            snprintf(path, sizeof path, "%s/f%06u_half%s.ppm", dir, g_frame, g_shown[1].moving ? "_cam" : "");
            write_ppm(path, half, 480 * g_scale, SH * g_scale, pw);
        }
        free(half);
        dumps++;
    }
    free(game);
}

/* ---- the backend --------------------------------------------------------- */

/* Whether FIT_TARGETS colour targets (with their MSAA ones) and two depth
 * buffers (with their depth as colour) can be made at the current size: what a game draws into. */
#define FIT_TARGETS 4
static int targets_fit(void) {
    SDL_GPUTexture *t[FIT_TARGETS * 2 + 2 * 3] = { 0 };     /* each depth buffer with MSAA: three */
    int n = 0, ok = 1;
    for (int i = 0; i < FIT_TARGETS && ok; i++) {
        ok = (t[n++] = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET |
                                    SDL_GPU_TEXTUREUSAGE_SAMPLER, SDL_GPU_SAMPLECOUNT_1, TH)) != NULL;
        if (ok && g_msaa > 1)
            ok = (t[n++] = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, g_samples, TH)) != NULL;
    }
    for (int i = 0; i < 2 && ok; i++) {
        ok = (t[n++] = make_texture(g_zfmt, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, g_samples, TH)) != NULL;
        if (ok && g_msaa > 1)
            ok = (t[n++] = make_texture(g_zcfmt, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, g_samples, TH)) != NULL &&
                 (t[n++] = make_texture(g_zcfmt, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, SDL_GPU_SAMPLECOUNT_1, TH)) != NULL;
    }
    for (int i = 0; i < n; i++)
        if (t[i]) SDL_ReleaseGPUTexture(g_dev, t[i]);
    return ok;
}

/* Whether the GPU's blend unit rounds a product as the software's mul8 does: gpu_draw leaves
 * it a blend with one factor that isn't one or zero (AMD's GPUs round some a step lower). Two
 * blends, drawn once at init on a 256 x 256 picture, each column a destination value and each
 * row a source alpha: a source factor applied in the shader with the destination's 1 - As,
 * and As with one, single-sampled; the pipelines made for it are let go. */
static int mul8(int a, int b) { return (a * b + 127) / 255; }
static int blend_rounds(void) {
    enum { N = 256 };
    const SDL_GPUSampleCount samples = g_samples;
    const int npipes = g_npipes;
    g_samples = SDL_GPU_SAMPLECOUNT_1;
    const int pw = TW * g_scale;
    SDL_GPUTexture *c = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, SDL_GPU_SAMPLECOUNT_1, N);
    SDL_GPUTexture *z = make_texture(g_zfmt, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, SDL_GPU_SAMPLECOUNT_1, N);
    const uint32_t vsize = N * 6 * sizeof(bpr_vert), tsize = (uint32_t)(pw * N * 4);
    const SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = vsize + tsize };
    SDL_GPUTransferBuffer *tb = c && z ? SDL_CreateGPUTransferBuffer(g_dev, &ti) : NULL;
    uint8_t *m = tb ? SDL_MapGPUTransferBuffer(g_dev, tb, false) : NULL;
    int ok = 1;
    for (int pass = 0; m && pass < 2 && ok; pass++) {
        bpr_vert *v = (bpr_vert *)m;
        memset(v, 0, vsize);
        for (int y = 0; y < N; y++)     /* row y: alpha y, a colour of its own */
            for (int k = 0; k < 6; k++) {
                static const int QX[6] = { 0, 1, 0, 1, 1, 0 }, QY[6] = { 0, 0, 1, 0, 1, 1 };
                bpr_vert *q = &v[y * 6 + k];
                q->pos[0] = QX[k] ? 1.0f : -1.0f;
                q->pos[1] = 1.0f - 2.0f * (float)(y + QY[k]) / N;
                q->pos[3] = 1.0f;
                q->col[0] = (float)((y * 37) & 255);
                q->col[1] = (float)(255 - y);
                q->col[2] = (float)((y * 101 + 50) & 255);
                q->col[3] = (float)y;
            }
        uint32_t *d = (uint32_t *)(m + vsize);   /* column x: destination x, 255 - x, 3x */
        for (int y = 0; y < N; y++)
            for (int x = 0; x < pw; x++)
                d[y * pw + x] = (uint32_t)(x & 255) | (uint32_t)(255 - (x & 255)) << 8 | (uint32_t)((x * 3) & 255) << 16;
        SDL_UnmapGPUTransferBuffer(g_dev, tb);
        m = NULL;                       /* mapped again after the draw; a break leaves it unmapped */
        const uint32_t key = 1u | (uint32_t)(pass ? ge_factor(2, 1) : SDL_GPU_BLENDFACTOR_ONE) << 1 |
                             (uint32_t)(pass ? SDL_GPU_BLENDFACTOR_ONE : ge_factor(3, 0)) << 5 |
                             (uint32_t)SDL_GPU_BLENDOP_ADD << 9 | 7u << 12;
        SDL_GPUGraphicsPipeline *pipe = make_pipeline(key, 0);
        SDL_GPUCommandBuffer *cmd = pipe ? SDL_AcquireGPUCommandBuffer(g_dev) : NULL;
        if (!cmd) { ok = 0; break; }
        SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
        const SDL_GPUTransferBufferLocation vl = { tb, 0 };
        const SDL_GPUBufferRegion vr = { g_b.vbuf, 0, vsize };
        SDL_UploadToGPUBuffer(cp, &vl, &vr, false);
        const SDL_GPUTextureTransferInfo tl = { .transfer_buffer = tb, .offset = vsize, .pixels_per_row = (Uint32)pw,
                                                .rows_per_layer = N };
        const SDL_GPUTextureRegion trg = { .texture = c, .w = (Uint32)pw, .h = N, .d = 1 };
        SDL_UploadToGPUTexture(cp, &tl, &trg, false);
        SDL_EndGPUCopyPass(cp);
        const SDL_GPUColorTargetInfo ci = { .texture = c, .load_op = SDL_GPU_LOADOP_LOAD, .store_op = SDL_GPU_STOREOP_STORE };
        const SDL_GPUDepthStencilTargetInfo di = { .texture = z, .load_op = SDL_GPU_LOADOP_CLEAR,
                                                   .store_op = SDL_GPU_STOREOP_DONT_CARE,
                                                   .stencil_load_op = SDL_GPU_LOADOP_DONT_CARE,
                                                   .stencil_store_op = SDL_GPU_STOREOP_DONT_CARE };
        SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, &ci, 1, &di);
        const SDL_GPUViewport vp = { 0, 0, N, N, 0, 1 };
        SDL_SetGPUViewport(rp, &vp);
        SDL_BindGPUGraphicsPipeline(rp, pipe);
        const SDL_GPUBufferBinding vb = { g_b.vbuf, 0 };
        SDL_BindGPUVertexBuffers(rp, 0, &vb, 1);
        const SDL_GPUTextureSamplerBinding sb = { g_dtex, g_dsamp };
        SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1);
        SDL_BindGPUFragmentStorageBuffers(rp, 0, &g_dummy, 1);
        frag_u u = { 0 };
        if (!pass) u.u0[0] = F_PREMUL | 2u << F_SRC;    /* As applied in the shader, as gpu_draw does */
        SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof u);
        SDL_DrawGPUPrimitives(rp, N * 6, 1, 0, 0);
        SDL_EndGPURenderPass(rp);
        SDL_SubmitGPUCommandBuffer(cmd);
        uint32_t *px = download(c, N);
        for (int y = 0; px && y < N && ok; y++)
            for (int x = 0; x < N && ok; x++) {
                const uint32_t got = px[y * pw + x];
                const int dc[3] = { x, 255 - x, (x * 3) & 255 }, sc[3] = { (y * 37) & 255, 255 - y, (y * 101 + 50) & 255 };
                for (int ch = 0; ch < 3; ch++) {
                    const int t = pass ? mul8(sc[ch], y) + dc[ch] : mul8(sc[ch], y) + mul8(dc[ch], 255 - y);
                    ok &= (int)((got >> (8 * ch)) & 255) == (t > 255 ? 255 : t);
                }
            }
        if (!px) ok = 0;
        free(px);
        m = SDL_MapGPUTransferBuffer(g_dev, tb, false);
    }
    if (m) SDL_UnmapGPUTransferBuffer(g_dev, tb);
    if (tb) SDL_ReleaseGPUTransferBuffer(g_dev, tb);
    if (c) SDL_ReleaseGPUTexture(g_dev, c);
    if (z) SDL_ReleaseGPUTexture(g_dev, z);
    for (int i = npipes; i < g_npipes; i++) SDL_ReleaseGPUGraphicsPipeline(g_dev, g_pipes[i].p);
    g_npipes = npipes;
    g_samples = samples;
    return ok;
}

static int bpr_init(int width, int height) {
    if (g_dev) return 0;
    SDL_GPUDevice *dev = bpr_platform_device();
    if (!dev) {     /* headless: a device of its own, no window */
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) SDL_Log("bpr: SDL video: %s", SDL_GetError());
        dev = bpr_gpu_device_create();
        if (!dev) { SDL_Log("bpr: no GPU device: %s", SDL_GetError()); return -1; }
    }
    /* Direct3D 12 takes DXIL, Vulkan SPIR-V, Metal MSL (source, compiled by the driver at init). */
    const SDL_GPUShaderFormat have = SDL_GetGPUShaderFormats(dev);
    const int k = (have & SDL_GPU_SHADERFORMAT_DXIL) ? 0 : (have & SDL_GPU_SHADERFORMAT_SPIRV) ? 1
                : (have & SDL_GPU_SHADERFORMAT_MSL) ? 2 : -1;
    if (k < 0) { SDL_Log("bpr: the GPU takes none of DXIL, SPIR-V and MSL"); return -1; }
#define CODE(n) (k == 0 ? ge_##n##_dxil : k == 1 ? ge_##n##_spirv : ge_##n##_msl)
#define SIZE(n) (k == 0 ? sizeof ge_##n##_dxil : k == 1 ? sizeof ge_##n##_spirv : sizeof ge_##n##_msl)
    g_dev = dev;
    const SDL_GPUShaderCreateInfo vs = {
        .code_size = SIZE(vs), .code = CODE(vs), .entrypoint = "vs_main",
        .format = k == 0 ? SDL_GPU_SHADERFORMAT_DXIL : k == 1 ? SDL_GPU_SHADERFORMAT_SPIRV : SDL_GPU_SHADERFORMAT_MSL,
        .stage = SDL_GPU_SHADERSTAGE_VERTEX };
    const SDL_GPUShaderCreateInfo ps = {
        .code_size = SIZE(ps), .code = CODE(ps),
        .entrypoint = "ps_main", .format = vs.format, .stage = SDL_GPU_SHADERSTAGE_FRAGMENT,
        .num_samplers = 1, .num_storage_buffers = 1, .num_uniform_buffers = 1 };
    g_vs = SDL_CreateGPUShader(g_dev, &vs);
    g_ps = SDL_CreateGPUShader(g_dev, &ps);
    SDL_GPUShaderCreateInfo pz = ps;
    pz.code_size = SIZE(pz);
    pz.code = CODE(pz);
    pz.entrypoint = "ps_depth";
    g_pz = SDL_CreateGPUShader(g_dev, &pz);
    SDL_GPUShaderCreateInfo pm = ps;
    pm.code_size = SIZE(pm);
    pm.code = CODE(pm);
    pm.entrypoint = "ps_msaa";
    g_pm = SDL_CreateGPUShader(g_dev, &pm);
    SDL_GPUComputePipelineCreateInfo ci = {
        .code_size = SIZE(ck), .code = CODE(ck),
        .entrypoint = "cs_pack", .format = vs.format, .num_samplers = 1, .num_readwrite_storage_buffers = 1,
        .num_uniform_buffers = 1, .threadcount_x = 64, .threadcount_y = 1, .threadcount_z = 1 };
    g_pack = SDL_CreateGPUComputePipeline(g_dev, &ci);
    ci.code_size = SIZE(cd);
    ci.code = CODE(cd);
    ci.entrypoint = "cs_decode";
    ci.num_samplers = 0;
    ci.num_readwrite_storage_buffers = 2;
    ci.threadcount_x = ci.threadcount_y = 8;
    g_decode = SDL_CreateGPUComputePipeline(g_dev, &ci);
    ci.code_size = SIZE(cz);
    ci.code = CODE(cz);
    ci.entrypoint = "cs_zpack";
    ci.num_samplers = 1;
    ci.num_readwrite_storage_buffers = 1;
    ci.threadcount_x = 64;
    ci.threadcount_y = 1;
    g_zpack = SDL_CreateGPUComputePipeline(g_dev, &ci);     /* none: depth under such textures is read back */
#undef CODE
#undef SIZE
    if (!g_pack || !g_decode) SDL_Log("bpr: no compute pipeline (%s): textures over GPU pictures are read back", SDL_GetError());
    g_zfmt = SDL_GPUTextureSupportsFormat(g_dev, SDL_GPU_TEXTUREFORMAT_D16_UNORM, SDL_GPU_TEXTURETYPE_2D,
                                          SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)
                 ? SDL_GPU_TEXTUREFORMAT_D16_UNORM : SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    const SDL_GPUBufferCreateInfo vb = { .usage = SDL_GPU_BUFFERUSAGE_VERTEX, .size = MAX_VERTS * sizeof(bpr_vert) };
    const SDL_GPUBufferCreateInfo db = { .usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, .size = 16 };
    g_b.vbuf = SDL_CreateGPUBuffer(g_dev, &vb);
    g_dummy = SDL_CreateGPUBuffer(g_dev, &db);
    g_b.v = malloc(MAX_VERTS * sizeof(bpr_vert));
    g_b.d = malloc(MAX_DRAWS * sizeof(draw_rec));
    g_mu = SDL_CreateMutex();
    g_pipe_mu = SDL_CreateMutex();
    const char *rc = SDL_getenv("BPR_REDRAW_CHECK");
    g_redraw_check = rc && rc[0] && SDL_strcmp(rc, "0") != 0;
    if (g_redraw_check) g_smooth = 1;
    if (g_smooth) {
        g_rb.vbuf = SDL_CreateGPUBuffer(g_dev, &vb);
        g_rb.v = malloc(MAX_VERTS * sizeof(bpr_vert));
        g_rb.d = malloc(MAX_DRAWS * sizeof(draw_rec));
    }
    if (!g_vs || !g_ps || !g_pz || !g_pm || !g_b.vbuf || !g_dummy || !g_b.v || !g_b.d || !g_mu || !g_pipe_mu ||
        (g_smooth && (!g_rb.vbuf || !g_rb.v || !g_rb.d))) {
        SDL_Log("bpr: init: %s", SDL_GetError());
        g_dev = NULL;   /* shortcut: what was made leaks; init fails at most once a run */
        return -1;
    }
    if (g_scale == 0) {     /* the smallest whole multiple that covers the display's height */
        const int h = bpr_platform_display_height();
        g_scale = SDL_clamp((h + SH - 1) / SH, 1, 8);
    }
    for (; g_msaa > 1; g_msaa /= 2) {
        g_samples = g_msaa == 8 ? SDL_GPU_SAMPLECOUNT_8 : g_msaa == 4 ? SDL_GPU_SAMPLECOUNT_4 : SDL_GPU_SAMPLECOUNT_2;
        /* Vulkan's sample count check ignores the format: R16 as a colour target is optional there. */
        g_zcfmt = SDL_GPUTextureSupportsFormat(g_dev, SDL_GPU_TEXTUREFORMAT_R16_UNORM, SDL_GPU_TEXTURETYPE_2D,
                                               SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) &&
                          SDL_GPUTextureSupportsSampleCount(g_dev, SDL_GPU_TEXTUREFORMAT_R16_UNORM, g_samples)
                      ? SDL_GPU_TEXTUREFORMAT_R16_UNORM : SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
        if (SDL_GPUTextureSupportsSampleCount(g_dev, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, g_samples) &&
            SDL_GPUTextureSupportsSampleCount(g_dev, g_zfmt, g_samples) &&
            SDL_GPUTextureSupportsSampleCount(g_dev, g_zcfmt, g_samples)) break;
    }
    if (g_msaa == 1) g_samples = SDL_GPU_SAMPLECOUNT_1;
    /* A target that can't be made later is drawn in software, so the size is
     * settled now: if a game's worth of targets doesn't fit, less MSAA, then
     * a smaller scale. */
    while (!targets_fit() && (g_msaa > 1 || g_scale > 1)) {
        if (g_msaa > 1) g_msaa /= 2;
        else g_scale--;
        g_samples = g_msaa == 8 ? SDL_GPU_SAMPLECOUNT_8 : g_msaa == 4 ? SDL_GPU_SAMPLECOUNT_4
                  : g_msaa == 2 ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1;
        SDL_Log("bpr: not enough GPU memory for the targets; trying %dx, MSAA %dx", g_scale, g_msaa);
    }
    SDL_SetAtomicInt(&g_msaa_n, g_msaa);
    /* What F_DREAD draws read: each thread that draws its own (the shader binds one with MSAA too). */
    const SDL_GPUSamplerCreateInfo si = { .min_filter = SDL_GPU_FILTER_NEAREST, .mag_filter = SDL_GPU_FILTER_NEAREST,
                                          .address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
                                          .address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
                                          .address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE };
    g_dsamp = SDL_CreateGPUSampler(g_dev, &si);
    g_dtex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, SDL_GPU_SAMPLECOUNT_1, SH);
    g_drows = SH;
    g_rdtex = g_smooth ? make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                      SDL_GPU_SAMPLECOUNT_1, TH)
                       : g_dtex;
    if (!g_dsamp || !g_dtex || !g_rdtex) {
        SDL_Log("bpr: init: %s", SDL_GetError());
        g_dev = NULL;
        return -1;
    }
    g_blend_rounds = blend_rounds();
    if (!g_blend_rounds)
        SDL_Log("bpr: the GPU's blending rounds unlike the software's: %s", g_scale == 1 && g_samples == SDL_GPU_SAMPLECOUNT_1
                ? "those blends read the target" : "left to the GPU's blending above 1x and with MSAA");
    bpr_prims_cover = g_scale == 1 && g_samples == SDL_GPU_SAMPLECOUNT_1;  /* the shader's exact path (u6.w bit 3) */
    bpr_prims_msaa = g_samples != SDL_GPU_SAMPLECOUNT_1;
    bpr_pack_close();
    for (int i = 0; i < g_npack_dirs; i++) {    /* the first, the first looked in */
        const char *dir = g_pack_dirs[i];
        if (!SDL_GetPathInfo(dir, NULL)) continue;     /* no folder: no pack, nothing said */
        int n = 0;
        char **files = SDL_GlobDirectory(dir, "*", 0, &n);
        const char *err = NULL;
        if (bpr_pack_open(dir, (const char *const *)files, files ? n : 0, g_game, &err) == 0)
            SDL_Log("bpr: texture pack %s", dir);
        else
            SDL_Log("bpr: texture pack %s not used: %s", dir, err);
        SDL_free(files);
    }
    const char *chk = SDL_getenv("BPR_CHECK");
    g_check = chk && chk[0] && SDL_strcmp(chk, "0") != 0;   /* BPR_CHECK=0 is off */
    const char *sw = SDL_getenv("BPR_SOFTWARE");
    g_sw = g_check || (sw && sw[0] == '1');
    const char *wd = SDL_getenv("BPR_WIDE");  /* widescreen for a host with no setting of its own */
    if (wd && !SDL_GetAtomicInt(&g_wide_max)) bpr_backend_widescreen((float)SDL_atof(wd));
    const char *wh = SDL_getenv("BPR_WIDE_HUD");
    if (wh && !SDL_GetAtomicInt(&g_wide_hud) && !SDL_strcasecmp(wh, "edges")) bpr_backend_widescreen_hud(BPR_HUD_EDGES);
    const char *upe = SDL_getenv("BPR_UPSCALE");  /* likewise texture upscaling */
    if (upe && !SDL_GetAtomicInt(&g_up_want)) bpr_backend_upscale(SDL_atoi(upe));
    wide_frame();
    SDL_Log("bpr: GPU backend on %s (%s), %dx, MSAA %dx%s%s%s", SDL_GetGPUDeviceDriver(g_dev),
            SDL_GetStringProperty(SDL_GetGPUDeviceProperties(g_dev), SDL_PROP_GPU_DEVICE_NAME_STRING, "?"), g_scale, g_msaa,
            g_full ? ", full colour" : "", g_smooth ? ", frames in between" : "",
            g_check ? ", checked against software" : g_sw ? ", software drawing too" : "");
    if (g_pipe_path) {
        g_pipe_record = pipe_list_load();
        if (g_nwarm) g_pipe_th = SDL_CreateThread(pipe_warm, "bpr pipelines", NULL);
    }
    return psp_render_software.init(width, height);
}

static void bpr_shutdown(void) {
    SDL_SetAtomicInt(&g_pipe_stop, 1);
    if (g_pipe_th) SDL_WaitThread(g_pipe_th, NULL);     /* after the one it's making */
    g_pipe_th = NULL;
    up_stop();
    room_stop();
    for (int i = 0; i < 2; i++)
        if (g_inflight[i]) {
            SDL_ReleaseGPUFence(g_dev, g_inflight[i]);
            g_inflight[i] = NULL;
        }
    psp_render_software.shutdown();
}

static uint32_t g_sw_addr, g_sw_stride;     /* the software's target, which may have no GPU one */
static int g_sw_fmt;

static void bpr_set_target(uint32_t addr, uint32_t stride, int fmt) {
    psp_render_software.set_target(addr, stride, fmt);
    g_sw_addr = addr;
    g_sw_stride = stride;
    g_sw_fmt = fmt;
    g_cur = -1;
    if (!addr || !stride || stride > TW) return;
    int i = find_target(addr);
    if (i < 0) {
        if (g_nt == MAX_TARGETS) {      /* drawn in software, at 1x */
            static int told;
            if (!told) { told = 1; SDL_Log("bpr: more than %d framebuffers: 0x%08X and later ones drawn in software", MAX_TARGETS, addr); }
            return;
        }
        SDL_GPUTexture *tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                           SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                           SDL_GPU_SAMPLECOUNT_1, SH);
        SDL_GPUTexture *ms = g_msaa > 1 ? make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                                       SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, g_samples, SH) : NULL;
        const SDL_GPUBufferCreateInfo bi = { .usage = TEXEL_USAGE, .size = TW * DRAW_ROWS * 4 };
        SDL_GPUBuffer *snap = SDL_CreateGPUBuffer(g_dev, &bi);
        if (!tex || !snap || (g_msaa > 1 && !ms)) {    /* drawn in software: the window shows VRAM */
            static int told;
            if (!told) { told = 1; SDL_Log("bpr: no GPU target for 0x%08X: %s", addr, SDL_GetError()); }
            if (tex) SDL_ReleaseGPUTexture(g_dev, tex);
            if (ms) SDL_ReleaseGPUTexture(g_dev, ms);
            if (snap) SDL_ReleaseGPUBuffer(g_dev, snap);
            return;
        }
        i = g_nt++;
        g_t[i] = (target){ addr, stride, fmt, tex, ms, snap, 1 };
        g_t[i].h = g_t[i].rows = SH;
    } else if ((g_t[i].stride != stride || g_t[i].fmt != fmt) &&
               !((!g_sw || g_check) && gpu_relayout(&g_t[i], fmt, stride))) {
        if (g_t[i].stale && (!g_sw || g_check)) vram_sync(&g_t[i]);   /* the GPU's picture, in the old layout, before VRAM replaces it */
        g_t[i].stride = stride;
        g_t[i].fmt = fmt;
        g_t[i].dirty = 1;
        g_t[i].wx0 = g_t[i].wx1 = 0;    /* the next snapshot takes all of VRAM */
    }
    take_over(&g_t[i]);
    g_cur = i;
}

/* Another picture drawn over t's bytes after t was (a target of another stride or format over
 * the same VRAM, as a texture drawn into a buffer's rows) goes to VRAM before t is drawn into
 * again, and t takes those rows from there (overdrawn), so what t doesn't draw over shows what
 * the PSP's one memory holds. */
static void take_over(target *t) {
    const uint32_t row = t->stride * (t->fmt == 3 ? 4u : 2u), ta = vram_addr(t->addr), tl = row * (uint32_t)t->h;
    for (int j = 0; j < g_nt; j++) {
        const target *u = &g_t[j];
        if (u == t || !u->stride || !u->stale || u->seq <= t->seq) continue;
        const uint32_t urow = u->stride * (u->fmt == 3 ? 4u : 2u), ua = vram_addr(u->addr);
        if (SDL_max(ta, ua + urow * (uint32_t)u->dy0) < SDL_min(ta + tl, ua + urow * (uint32_t)u->dy1)) {
            if (g_sw && !g_check) { overdrawn(u); continue; }  /* VRAM exact already: no read-back */
            g_taken++;
            sync_older(ta, tl, UINT64_MAX);     /* t's own picture first where it is older */
            return;
        }
    }
}

/* u's picture, its box, just went to VRAM: targets last drawn before it over the same bytes take
 * those rows from VRAM before their next draw (written); newer ones keep their own. shortcut: one
 * still stale (drawn since VRAM had it) keeps its picture there too, as its own pixels would go;
 * sync_older syncs the older ones first, so only a texture's pack (gpu_texels) can leave one. */
static void overdrawn(const target *u) {
    const uint32_t urow = u->stride * (u->fmt == 3 ? 4u : 2u), ua = vram_addr(u->addr);
    const uint32_t lo = ua + urow * (uint32_t)u->dy0, hi = ua + urow * (uint32_t)u->dy1;
    for (int j = 0; j < g_nt; j++) {
        target *t = &g_t[j];
        if (t == u || !t->stride || t->stale || t->seq >= u->seq) continue;
        const uint32_t row = t->stride * (t->fmt == 3 ? 4u : 2u), ta = vram_addr(t->addr);
        const uint32_t a = SDL_max(ta, lo), b = SDL_min(ta + row * (uint32_t)t->h, hi);
        if (a < b) written(t, 0, (int)t->stride, (int)((a - ta) / row), (int)((b - ta + row - 1) / row));
    }
}

/* The rows the software can draw a primitive into: its vertices' (a row wider; the scissor's
 * when one is behind the eye), within the scissor and the software's 480 x 272. */
static void sw_rows(const psp_vertex *v, int count, const psp_draw_state *st, int *y0, int *y1) {
    int a = st->sc_y1 + 1, b = st->sc_y0 - 1;
    for (int i = 0; i < count; i++) {
        if (v[i].behind) { a = st->sc_y0; b = st->sc_y1; break; }
        a = SDL_min(a, (v[i].y >> 4) - 1);
        b = SDL_max(b, (v[i].y >> 4) + 1);
    }
    *y0 = SDL_max(a, SDL_max(st->sc_y0, 0));
    *y1 = SDL_min(b, SDL_min(st->sc_y1, 271));
}

/* Rows y0..y1 of a buffer at addr, `stride` pixels of b bytes, which the software alone draws
 * (up to column xe - 1 of the last, which a stride under 480 wraps past): reported as a host's
 * write, so GPU pictures and depth over them take VRAM's before their next draw. */
static void sw_writes(uint32_t addr, uint32_t stride, uint32_t b, int y0, int y1, int xe) {
    addr = vram_addr(addr);
    if (!stride || addr - 0x04000000u >= 0x00200000u || y0 < 0 || y1 < y0 || xe <= 0) return;
    const uint32_t lo = addr + (uint32_t)y0 * stride * b;
    const uint32_t hi = SDL_min(addr + ((uint32_t)y1 * stride + (uint32_t)xe) * b, 0x04200000u);
    if (lo < hi) bpr_vram_access(lo, hi - lo, 1);
}

/* The next frame's squeeze (bpr_backend_widescreen): the window's aspect within the PSP's and
 * the widest asked for (headless, that widest). Off while the software draws: VRAM is its. */
static void wide_frame(void) {
    const int mx = SDL_GetAtomicInt(&g_wide_max), win = SDL_GetAtomicInt(&g_wide_win);
    const float a = mx && !g_sw ? (float)(win > 0 ? SDL_min(win, mx) : mx) / 1000.0f : 0.0f;
    g_wide_a = a > PSP_ASPECT * 1.03f ? a : PSP_ASPECT;    /* a 16:9 window gains too little to resample */
    g_wide_k = PSP_ASPECT / g_wide_a;
}

/* Widescreen: a primitive drawn into a full-width buffer the game shows (presented in the last
 * eight presents: not a texture drawn off screen), with the whole width's scissor, is squeezed
 * toward the screen's middle, so the window's stretch shows more of the scene around it. 3D in
 * perspective through its transform (x scale times g_wide_k, the viewport's middle moved
 * likewise, so what lay past the PSP's edges comes in), which marks the buffer wide; 2D, and 3D
 * in an orthographic projection, while the buffer is wide, about x = 240, so a HUD keeps the
 * PSP's aspect (BPR_HUD_EDGES: one in the left or right 40% about that edge instead, so it stays
 * at the screen's edge). Left as it is: clears, primitives across the whole width (a fade, an
 * overlay), 2D textured from a buffer drawn on the GPU (a copy of the frame: a whole-screen one
 * gives the buffer its source's aspect) and anything before the buffer is wide, which the stretch
 * widens with the picture. A colour clear or an opaque 2D picture over the whole screen, or the
 * CPU writing it (a movie; a CPU copy of a wide picture keeps it, snapshot), starts the buffer
 * over at the PSP's aspect, which it is shown at until 3D in perspective comes. */
static int wide_across(const psp_vertex *v, int count, int rows) {
    int lo = SDL_MAX_SINT32, hi = SDL_MIN_SINT32, top = SDL_MAX_SINT32, bot = SDL_MIN_SINT32;
    for (int i = 0; i < count; i++) {
        if (v[i].behind) return 0;
        lo = SDL_min(lo, v[i].x);
        hi = SDL_max(hi, v[i].x);
        top = SDL_min(top, v[i].y);
        bot = SDL_max(bot, v[i].y);
    }
    return lo <= 16 && hi >= 479 * 16 && (!rows || (top <= 16 && bot >= 271 * 16));
}

static psp_vertex *g_widev;
static int g_cwidev;

/* Writes every pixel over the whole screen, reading none (not a blended overlay). */
static int copy_whole(const psp_draw_state *st, const psp_vertex *v, int count) {
    return !st->blend && !st->atest && !(st->ctest && st->ctest_func != 1) && !st->stest &&
           !(st->ztest && st->zfunc != 1) && !(st->write_mask & 0xFFFFFFu) && !(st->logic && st->logic_op != 3) &&
           wide_across(v, count, 1);
}
static const psp_vertex *wide(int prim, const psp_vertex *v, int count, const psp_draw_state **pst,
                              psp_draw_state *ws, psp_xform *wx) {
    const psp_draw_state *st = *pst;
    g_wide_one = 0;
    if (g_wide_k >= 1.0f || g_cur < 0 || st->sc_x0 > 0 || st->sc_x1 < 479 || g_t[g_cur].stride < 480 ||
        !g_t[g_cur].shown || g_frame + 1 - g_t[g_cur].shown > 8)
        return v;
    target *t = &g_t[g_cur];
    if (st->clear) {
        if (st->clear_color && wide_across(v, count, 1)) t->wide = 0;
        return v;
    }
    const float *P = st->xf ? st->xf->proj : NULL;
    const int flat = !P || (P[3] == 0 && P[7] == 0 && P[11] == 0 && P[15] == 1);    /* 2D, or orthographic */
    float anchor = 240.0f;              /* the x it is squeezed about */
    if (flat) {
        int copy = 0;                   /* textured from a buffer drawn on the GPU */
        for (int i = 0; st->tex_enable && !copy && i < g_nt; i++) {
            const target *s = &g_t[i];
            const uint32_t a = vram_addr(st->tex_addr), ta = vram_addr(s->addr), rowb = s->stride * (s->fmt == 3 ? 4u : 2u);
            if (!s->stride || a < ta || a >= ta + rowb * (uint32_t)s->h) continue;
            /* Not where the CPU wrote since (a texture over bytes a buffer once used). */
            const int row = (int)((a - ta) / rowb);
            if (s->dirty && (s->wx1 <= s->wx0 || (row >= s->wy0 && row < s->wy1))) continue;
            copy = 1;
            if (s != t && s->shown && g_frame + 1 - s->shown <= 8 && copy_whole(st, v, count))
                t->wide = s->wide;      /* a shown frame copied over all of it: its aspect */
        }
        if (!P && !copy && copy_whole(st, v, count)) t->wide = 0;    /* a new picture */
        if (!t->wide || copy || wide_across(v, count, 0)) return v;
        if (SDL_GetAtomicInt(&g_wide_hud) == BPR_HUD_EDGES) {
            int lo = SDL_MAX_SINT32, hi = SDL_MIN_SINT32;
            for (int i = 0; i < count; i++) { lo = SDL_min(lo, v[i].x); hi = SDL_max(hi, v[i].x); }
            anchor = hi <= 192 * 16 ? 0.0f : lo >= 288 * 16 ? 480.0f : 240.0f;
        }
        g_wide_one = !st->xf && bpr_one_to_one(prim, v, count);
    }
    psp_vertex *o = grow(g_widev, &g_cwidev, count, sizeof *o);
    if (!o) return v;
    g_widev = o;
    if (st->xf) {
        *wx = *st->xf;
        wx->xscale *= g_wide_k;
        wx->xpos = wx->offx + anchor + (wx->xpos - wx->offx - anchor) * g_wide_k;
        *ws = *st;
        ws->xf = wx;
        *pst = ws;
        if (!flat) t->wide = g_wide_a;
    }
    for (int i = 0; i < count; i++) {
        o[i] = v[i];
        if (!st->xf) o[i].x = (int)(anchor * 16) + (int)SDL_lroundf((float)(v[i].x - (int)(anchor * 16)) * g_wide_k);
        else if (!o[i].behind) psp_project(wx, o[i].clip, &o[i]);
    }
    return o;
}

static void bpr_draw(int prim, const psp_vertex *v, int count, const psp_draw_state *st) {
    room_keep(prim, v, count, st, g_sw_addr);
    psp_draw_state ws;
    psp_xform wx;
    v = wide(prim, v, count, &st, &ws, &wx);
    gpu_draw(prim, v, count, st);       /* first: it may snapshot VRAM as it was before this primitive */
    if (g_sw || g_cur < 0 || g_one) {   /* < 0: no GPU target, VRAM is shown */
        if (g_cur < 0 || g_one) {
            /* The software draws over VRAM: what it reads there (its target, depth, a texture over
             * another picture) gets the GPU's first, in draw order. */
            vm_flush(0x04000000u, 0x00200000u);
            vram_read(0x04000000u, 0x00200000u);
        }
        if (g_cur < 0) {                /* what it writes, as a host's write (software_one does g_one's) */
            int y0, y1;
            const int xe = SDL_min(st->sc_x1, 479) + 1;
            sw_rows(v, count, st, &y0, &y1);
            sw_writes(g_sw_addr, g_sw_stride, g_sw_fmt == 3 ? 4u : 2u, y0, y1, xe);
            if (st->zaddr && st->zbw > 0 && (st->clear ? st->clear_depth : st->ztest && st->zwrite))
                sw_writes(st->zaddr, (uint32_t)st->zbw, 2u, y0, y1, xe);
            g_rec.ok = 0;               /* not kept: a redraw would leave this primitive out */
        }
        /* The GE's drawing, not the CPU's (psprecomp's run_list is quiet too; a host may call draw
         * itself): its pixel reads and writes, reported as the host's, would copy the GPU's picture
         * and depth back mid-primitive. */
        psp_mem_vram_quiet(+1);
        psp_render_software.draw(prim, v, count, st);
        psp_mem_vram_quiet(-1);
        if (g_cur < 0 || g_one) tex_written(0x04000000u, 0x00200000u);   /* its colour and depth */
    }
    g_one = 0;
}

static void bpr_finish(void) { psp_render_software.finish(); }

static void bpr_present(uint32_t addr, uint32_t stride, int fmt) {
    room_frame(addr);
    g_dl_worst = SDL_max(g_dl_worst, g_dl_ns - g_dl_frame);   /* the frame just ended's read-back waits */
    g_dl_frame = g_dl_ns;
    psp_render_software.present(addr, stride, fmt);
    const int i = find_target(vram_addr(addr));    /* targets are at 0x04..., a game may show 0x44... */
    target *t = i >= 0 && g_t[i].stride == stride && g_t[i].fmt == fmt ? &g_t[i] : NULL;
    if (t && t->dirty) snapshot(t, zbuf_for(0));    /* the CPU wrote it: a movie frame, say */
    if (!t) vm_flush(addr, stride * SH * (fmt == 3 ? 4u : 2u));     /* the window shows VRAM */
    flush();
    /* At most two frames queued on the GPU, as a swapchain allows: the window's thread waits for
     * its own presents, not for the game's draws, so a GPU slower than the game (high scale and
     * MSAA, or a run without a window on a fast clock) queued frames, each holding its uploads
     * and uniform buffers, until memory ran out. */
    SDL_GPUFence **slot = &g_inflight[g_frame & 1];
    if (*slot) {
        SDL_WaitForGPUFences(g_dev, true, slot, 1);
        SDL_ReleaseGPUFence(g_dev, *slot);
    }
    SDL_GPUCommandBuffer *mark = SDL_AcquireGPUCommandBuffer(g_dev);
    *slot = mark ? SDL_SubmitGPUCommandBufferAndAcquireFence(mark) : NULL;
    up_install();                       /* textures the workers upscaled, from the next frame */
    g_present_ns = SDL_GetTicksNS();
    if (t) resolve(t);                  /* the window, check and kept frames read the picture */
    if (t && g_check) check(t);
    if (t) t->shown = g_frame + 1;
    if (t && g_wide_k >= 1.0f) t->wide = 0;     /* drawn without widescreen (turned off, or a 16:9 window) */
    struct shown_pic *sp = &g_pics[g_npic++ % 8];
    sp->tex = t ? t->tex : NULL;
    sp->aspect = t && t->wide > 0 ? t->wide : PSP_ASPECT;
    SDL_SetAtomicPointer(&g_picture, sp);   /* first: until t is kept, the window shows it as is */
    if (g_smooth) {
        if (t && g_redraw_check && g_shown[1].moving && drawn_into(i)) redraw_check(t, 1);    /* before t is kept */
        if (cut(t ? i : -1) && g_redraw_check) redraw_check(t, 0);
    }
    g_frame++;
    g_cpu_wide_bytes = 0;
    wide_frame();
    int n = 0;
    for (int k = 0; k < g_ndead; k++)
        if (g_frame - g_dead[k].frame >= 3) SDL_ReleaseGPUTexture(g_dev, g_dead[k].tex);
        else g_dead[n++] = g_dead[k];
    g_ndead = n;
}

/* The GPU's picture of t into guest VRAM, at the PSP's size (a scale x scale block's mean
 * a pixel), for something about to read it while the software does not draw: only the box
 * the GPU drew into, so VRAM elsewhere keeps what the CPU put there. What the CPU wrote
 * goes to the GPU first, so it is in the picture. Depth goes back on its own (zsync). With
 * BPR_CHECK, where the software keeps VRAM exact, it is compared with VRAM instead: pixels
 * off by more than 8 in a colour channel are counted (g_cmiss), as check() counts them. */
static void vram_sync(target *t) {
    if (!g_sw) vm_flush(t->addr, t->stride * (uint32_t)t->h * (t->fmt == 3 ? 4u : 2u));    /* older than the picture: in VRAM first */
    sync_older(t->addr, t->stride * (uint32_t)t->dy1 * (t->fmt == 3 ? 4u : 2u), t->seq);
    if (t->dirty) snapshot(t, zbuf_for(0));
    if (t->dirty) return;               /* not taken (no memory): the download would cover what the CPU wrote */
    flush();
    resolve(t);
    uint32_t *gpu = download(t->tex, t->dy1);
    if (!gpu) return;                   /* still stale: the next read tries again */
    t->stale = 0;
    overdrawn(t);                       /* VRAM holds t's picture there now (the software's under BPR_CHECK) */
    g_syncs++;
    tex_written(t->addr, t->stride * (uint32_t)t->dy1 * (t->fmt == 3 ? 4u : 2u));
    long miss = 0;
    const int sc = g_scale, pw = TW * sc;
    const uint32_t bytes = t->fmt == 3 ? 4u : 2u, n = (uint32_t)(sc * sc);
    const uint32_t xe = (uint32_t)t->dx1 < t->stride ? (uint32_t)t->dx1 : t->stride;
    for (int y = t->dy0; y < t->dy1; y++) {
        uint8_t *row = psp_mem_ptr(t->addr + (uint32_t)y * t->stride * bytes, t->stride * bytes);
        if (!row) continue;
        for (uint32_t x = (uint32_t)t->dx0; x < xe; x++) {
            uint32_t acc[4] = { 0, 0, 0, 0 };
            for (int j = 0; j < sc; j++)
                for (int i = 0; i < sc; i++) {
                    const uint32_t c = gpu[(y * sc + j) * pw + (int)x * sc + i];
                    for (int k = 0; k < 4; k++) acc[k] += (c >> (8 * k)) & 0xFF;
                }
            const uint32_t r = (acc[0] + n / 2) / n, g = (acc[1] + n / 2) / n, b = (acc[2] + n / 2) / n,
                           a = (acc[3] + n / 2) / n;
            /* The pixel as VRAM stores it: what is written, and what the check compares. */
            const uint32_t c = bytes == 4 ? r | g << 8 | b << 16 | a << 24
                             : t->fmt == 0 ? r >> 3 | (g >> 2) << 5 | (b >> 3) << 11
                             : t->fmt == 1 ? r >> 3 | (g >> 3) << 5 | (b >> 3) << 10 | (a >> 7) << 15
                                           : r >> 4 | (g >> 4) << 4 | (b >> 4) << 8 | (a >> 4) << 12;
            if (g_sw) {
                uint32_t v = 0;
                memcpy(&v, row + x * bytes, bytes);
                if (newer_over(t->addr + ((uint32_t)y * t->stride + x) * bytes, t->seq)) continue;
                const uint32_t ce = bytes == 2 ? psp_color_expand(c, t->fmt) : c;
                if (bytes == 2) v = psp_color_expand(v, t->fmt);
                int off = 0;
                for (int k = 0; k < 3; k++) {     /* colour: alpha is the stencil's */
                    const int dk = (int)((ce >> (8 * k)) & 0xFF) - (int)((v >> (8 * k)) & 0xFF);
                    off |= dk > 8 || dk < -8;
                }
                miss += off;
            } else {
                memcpy(row + x * bytes, &c, bytes);     /* little-endian: the low bytes */
            }
        }
    }
    if (miss && !g_cmiss) SDL_Log("bpr check: 0x%08X read back with %ld pixels unlike the software's (the first)", t->addr, miss);
    g_cmiss += (uint64_t)miss;
    free(gpu);
}

/* A VRAM address as targets and depth buffers have it: without the cache mirror's
 * segment bits, and through VRAM's own mirrors (0x04200000 on) to the 2 MB they show. */
static uint32_t vram_addr(uint32_t a) {
    a &= PSP_ADDR_MASK;
    return a - 0x04000000u < 0x00800000u ? 0x04000000u + (a & 0x001FFFFFu) : a;
}

/* Under BPR_CHECK: the byte at a is in the box of a picture or depth the GPU drew after draw
 * seq and has yet to sync, so VRAM there (the software's) holds that newer one's. */
static int newer_over(uint32_t a, uint64_t seq) {
    a = vram_addr(a);
    for (int i = 0; i < g_nt; i++) {
        const target *t = &g_t[i];
        if (!t->stride) continue;
        const uint32_t b = t->fmt == 3 ? 4u : 2u, o = a - vram_addr(t->addr), x = o % (t->stride * b) / b, y = o / (t->stride * b);
        if (t->stale && t->seq > seq && a >= vram_addr(t->addr) && (int)y >= t->dy0 && (int)y < t->dy1 &&
            (int)x >= t->dx0 && (int)x < t->dx1) return 1;
    }
    for (int i = 0; i < g_nz; i++) {
        const zbuf *z = &g_z[i];
        if (!z->addr || !z->zbw) continue;
        const uint32_t o = a - vram_addr(z->addr), x = o % (z->zbw * 2) / 2, y = o / (z->zbw * 2);
        if (z->stale && z->seq > seq && a >= vram_addr(z->addr) && (int)y >= z->dy0 && (int)y < z->dy1 &&
            (int)x >= z->dx0 && (int)x < z->dx1) return 1;
    }
    return 0;
}

/* The GPU's depth in zb into guest VRAM, for something about to read it while the software
 * doesn't draw: the box the GPU wrote, the depth at each PSP pixel's sample point. With
 * BPR_CHECK, where the software keeps VRAM exact, it is compared with VRAM instead and the
 * pixels that differ counted (g_zmiss). With MSAA the depth as colour, its samples resolved
 * (at an edge, their mean). */
static void zsync(zbuf *zb) {
    if (!zb->stale) return;
    vm_flush(zb->addr, zb->zbw * (uint32_t)zb->h * 2);     /* older than the depth: in VRAM first */
    sync_older(vram_addr(zb->addr), zb->zbw * (uint32_t)zb->dy1 * 2, zb->seq);
    flush();
    SDL_GPUTexture *from = zb->tex;
    int d16 = g_zfmt == SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    if (zb->zc) {
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
        if (!cmd) return;
        const SDL_GPUColorTargetInfo ci = { .texture = zb->zc, .load_op = SDL_GPU_LOADOP_LOAD,
                                            .store_op = SDL_GPU_STOREOP_RESOLVE_AND_STORE, .resolve_texture = zb->zr };
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &ci, 1, NULL));
        SDL_SubmitGPUCommandBuffer(cmd);
        from = zb->zr;
        d16 = g_zcfmt == SDL_GPU_TEXTUREFORMAT_R16_UNORM;
    }
    const int sc = g_scale, k = sc * 7 / 16, pw = TW * sc;
    const uint64_t dl0 = g_dl_ns;
    uint8_t *gpu = download_bytes(from, zb->rows, d16 ? 2 : 4);
    g_zdl_ns += g_dl_ns - dl0;
    if (!gpu) return;                   /* still stale: the next read tries again */
    zb->stale = 0;
    g_zsyncs++;
    tex_written(zb->addr, zb->zbw * (uint32_t)zb->dy1 * 2u);
    const int xe = SDL_min(zb->dx1, (int)zb->zbw), ye = SDL_min(SDL_min(zb->dy1, zb->h), zb->rows);   /* rows: its texture's */
    long miss = 0;
    for (int y = zb->dy0; y < ye; y++) {
        uint8_t *row = psp_mem_ptr(zb->addr + (uint32_t)y * zb->zbw * 2, zb->zbw * 2);
        if (!row) continue;
        for (int x = zb->dx0; x < xe; x++) {
            const size_t at = (size_t)(y * sc + k) * pw + (size_t)(x * sc + k);
            uint16_t z;
            if (d16) memcpy(&z, gpu + at * 2, 2);
            else { float f; memcpy(&f, gpu + at * 4, 4); z = (uint16_t)(SDL_clamp(f, 0.0f, 1.0f) * 65535.0f + 0.5f); }
            if (g_sw) {
                uint16_t v;
                memcpy(&v, row + x * 2, 2);
                if (newer_over(zb->addr + ((uint32_t)y * zb->zbw + (uint32_t)x) * 2, zb->seq)) continue;
                miss += v != z;
            } else {
                memcpy(row + x * 2, &z, 2);
            }
        }
    }
    if (miss && !g_zmiss) SDL_Log("bpr check: depth at 0x%08X read back with %ld pixels unlike the software's (the first)", zb->addr, miss);
    g_zmiss += (uint64_t)miss;
    free(gpu);
}

/* Guest bytes addr..addr + size changed (a picture or depth copied back, a write the host
 * reported, the software drawing): textures over them are hashed again at their next use,
 * not taken as checked this frame -- a game drawing into a buffer, texturing from it, then
 * drawing into it again and texturing from it once more within one frame. */
static void tex_written(uint32_t addr, uint32_t size) {
    addr = vram_addr(addr);
    if (g_chk_frame != g_frame || addr >= g_chk_hi || addr + size <= g_chk_lo) return;   /* past every checked texture */
    for (int k = 0; k < MAX_TEX; k++)
        if (g_tex[k].buf && g_tex[k].checked == g_frame && addr < g_tex[k].hi && addr + size > g_tex[k].lo)
            g_tex[k].checked = g_frame - 1;
}

/* VRAM from addr for size bytes is about to be read: targets there the GPU drew since get
 * its picture, and depth buffers its depth. Nothing while the software draws (VRAM is
 * exact), but with BPR_CHECK both are compared with it (vram_sync, zsync). */
static void vram_read(uint32_t addr, uint32_t size) {
    if (g_sw && !g_check) return;
    vm_flush(addr, size);
    sync_older(vram_addr(addr), size, UINT64_MAX);
}

/* Stale pictures and depth over addr..addr + size drawn before draw `before`, in the order
 * they were drawn, the last on top: before a newer one over the same bytes goes to VRAM, so
 * an older one synced later does not land on it. */
static void sync_older(uint32_t addr, uint32_t size, uint64_t before) {
    int done[MAX_TARGETS] = { 0 }, zdone[MAX_ZBUFS] = { 0 };    /* each once: a sync that fails leaves it stale */
    for (;;) {
        int t = -1, z = -1;
        for (int i = 0; i < g_nt; i++) {
            const uint32_t len = g_t[i].stride * (uint32_t)g_t[i].h * (g_t[i].fmt == 3 ? 4u : 2u);
            if (!done[i] && g_t[i].stale && g_t[i].seq < before && addr < g_t[i].addr + len && addr + size > g_t[i].addr &&
                (t < 0 || g_t[i].seq < g_t[t].seq)) t = i;
        }
        for (int i = 0; i < g_nz; i++) {
            const uint32_t len = g_z[i].zbw * (uint32_t)g_z[i].h * 2;
            if (!zdone[i] && g_z[i].stale && g_z[i].seq < before && g_z[i].addr && addr < g_z[i].addr + len && addr + size > g_z[i].addr &&
                (z < 0 || g_z[i].seq < g_z[z].seq)) z = i;
        }
        if (z >= 0 && (t < 0 || g_z[z].seq < g_t[t].seq)) { zdone[z] = 1; zsync(&g_z[z]); }  /* a tie, one draw's: the picture first */
        else if (t >= 0) { done[t] = 1; vram_sync(&g_t[t]); }
        else break;
    }
}

/* VRAM in x0..x1, y0..y1 (PSP pixels, ends excluded) is newer than t's picture: it
 * goes to the GPU before t's next GPU draw, with what was written before if the two
 * make one box or VRAM is current all over, else that goes to the GPU first. */
static void written(target *t, int x0, int x1, int y0, int y1) {
    if (t->dirty && t->wx1 <= t->wx0) return;   /* a whole snapshot is due already: keep it whole */
    if (t->dirty) {
        const int bx0 = t->wx0 < x0 ? t->wx0 : x0, bx1 = t->wx1 > x1 ? t->wx1 : x1;
        const int by0 = t->wy0 < y0 ? t->wy0 : y0, by1 = t->wy1 > y1 ? t->wy1 : y1;
        const int ix = (t->wx1 < x1 ? t->wx1 : x1) - (t->wx0 > x0 ? t->wx0 : x0);
        const int iy = (t->wy1 < y1 ? t->wy1 : y1) - (t->wy0 > y0 ? t->wy0 : y0);
        const long both = (long)(t->wx1 - t->wx0) * (t->wy1 - t->wy0) + (long)(x1 - x0) * (y1 - y0) -
                          (ix > 0 && iy > 0 ? (long)ix * iy : 0);
        if (!t->stale || g_sw || (long)(bx1 - bx0) * (by1 - by0) == both) { x0 = bx0; x1 = bx1; y0 = by0; y1 = by1; }
        else {
            snapshot(t, zbuf_for(0));
            if (t->dirty) { x0 = bx0; x1 = bx1; y0 = by0; y1 = by1; }   /* not taken: one box after all */
        }
    }
    t->dirty = 1;
    t->wx0 = x0; t->wx1 = x1; t->wy0 = y0; t->wy1 = y1;
}

/* A primitive this path leaves to the software (mip levels past 1024 texels; past the target's
 * stride and as wide as it, with a vertex behind the eye, or with depth of another stride): the target's picture and depth go to
 * VRAM, the software draws the primitive into it (bpr_draw), and the box it can cover
 * goes back to the GPU before the next GPU draw, at the PSP's size there. The GPU draws
 * everything else on. */
static void software_one(const psp_vertex *v, int count, const psp_draw_state *st, int x0, int y0, int x1, int y1) {
    target *t = &g_t[g_cur];
    g_soft++;
    g_one = 1;
    g_rec.ok = 0;                       /* not kept: a redraw would leave this primitive out */
    if (t->stale && (!g_sw || g_check)) vram_sync(t);     /* compared under BPR_CHECK */
    int bx0 = x1 + 1, by0 = y1 + 1, bx1 = x0 - 1, by1 = y0 - 1;   /* the vertices' box, a pixel wider */
    for (int i = 0; i < count; i++) {
        if (v[i].behind) { bx0 = x0; by0 = y0; bx1 = x1; by1 = y1; break; }
        const int px = v[i].x >> 4, py = v[i].y >> 4;
        if (px - 1 < bx0) bx0 = px - 1;
        if (py - 1 < by0) by0 = py - 1;
        if (px + 1 > bx1) bx1 = px + 1;
        if (py + 1 > by1) by1 = py + 1;
    }
    bx0 = bx0 < x0 ? x0 : bx0; by0 = by0 < y0 ? y0 : by0;
    bx1 = bx1 > x1 ? x1 : bx1; by1 = by1 > y1 ? y1 : by1;
    const int stride = (int)t->stride;
    if (bx1 >= stride && by1 >= by0)    /* past the stride: whole rows, as far as it wraps */
        written(t, 0, stride, by0, SDL_min(by1 + 1 + bx1 / stride, t->h));
    else if (bx1 >= bx0 && by1 >= by0)
        written(t, bx0, bx1 + 1, by0, by1 + 1);
    /* Its depth: VRAM gets the GPU's first, so the software tests against it, and the
     * GPU's buffer then takes VRAM's (with MSAA, one depth per pixel). */
    const int z = st->zaddr && st->zbw > 0 ? zbuf_for(st->zaddr) : -1;
    if (z >= 0) {
        if (!g_sw || g_check) zsync(&g_z[z]);
        if ((st->clear ? st->clear_depth : st->ztest && st->zwrite) && (g_sw || st->clear || !g_z[z].stale)) {
            g_z[z].dirty = 1;
            g_z[z].zbw = (uint32_t)st->zbw;
        }
    }
}

/* A CPU write to a framebuffer the GPU draws into, reported before it lands: the GPU's
 * copy is out of date, and VRAM replaces it before the next GPU draw or present -- all of
 * it while the software draws (VRAM is exact), else the box written. Writes that don't
 * make one box together are taken one box at a time, and a write whose box is larger
 * than it first gets the GPU's picture into VRAM, so a snapshot never takes pixels VRAM
 * has stale. A read first gets the GPU's picture into VRAM (vram_read). */
static void bpr_vram_access(uint32_t addr, uint32_t size, int write) {
    if (!write) {
        const uint32_t a = vram_addr(addr);
        for (int i = 0; i < g_nt; i++) {
            const target *t = &g_t[i];
            if (t->wide > 0 && a >= t->addr && a < t->addr + t->stride * (uint32_t)t->h * (t->fmt == 3 ? 4u : 2u)) {
                g_cpu_wide_bytes += size;
                g_cpu_wide_a = t->wide;
                break;
            }
        }
        vram_read(addr, size);
        return;
    }
    vm_flush(addr, size);               /* the write lands over what copy-backs left there */
    tex_written(addr, size);
    addr = vram_addr(addr);             /* the CPU writes VRAM through its uncached mirror too */
    for (int i = 0; i < g_nt; i++) {
        target *t = &g_t[i];
        const uint32_t bytes = t->fmt == 3 ? 4u : 2u, rowb = t->stride * bytes, len = rowb * (uint32_t)t->h;
        if (!(addr < t->addr + len && addr + size > t->addr)) continue;
        /* The rows and columns written, within the target. */
        const uint32_t s = addr > t->addr ? addr - t->addr : 0, e = (addr + size < t->addr + len ? addr + size - t->addr : len) - 1;
        int x0 = (int)(s % rowb / bytes), x1 = (int)(e % rowb / bytes) + 1;
        int y0 = (int)(s / rowb), y1 = (int)(e / rowb) + 1;
        /* The box goes past the write (part of a pixel, or rows begun or ended part way):
         * VRAM there has to be current first. */
        const int wider = s % bytes || (e + 1) % bytes || (y1 - y0 > 1 && (s % rowb || (e + 1) % rowb));
        if (y1 - y0 > 1) { x0 = 0; x1 = (int)t->stride; }
        if (wider && t->stale && (!g_sw || g_check)) vram_sync(t);
        t->grown = 0;                   /* the CPU's now, not the target's own picture */
        written(t, x0, x1, y0, y1);
    }
    for (int i = 0; i < g_nz; i++) {
        const uint32_t len = g_z[i].zbw * (uint32_t)g_z[i].h * 2;
        if (!g_z[i].addr || !(addr < g_z[i].addr + len && addr + size > g_z[i].addr)) continue;
        if (!g_sw || g_check) zsync(&g_z[i]);   /* the GPU's depth first (compared under BPR_CHECK): VRAM's then replaces all of it */
        g_z[i].dirty = 1;
    }
}

/* A video frame decoded into `size` bytes at `addr` (psprecomp's video
 * hook): textures there are a video's for the next 4 frames. */
static void bpr_video(uint32_t addr, uint32_t size) {
    int k = 0;
    for (int i = 0; i < (int)SDL_arraysize(g_video); i++) {
        if (g_video[i].addr == addr) { k = i; break; }
        if (g_frame - g_video[i].frame > g_frame - g_video[k].frame) k = i;     /* else the oldest */
    }
    g_video[k].addr = addr;
    g_video[k].size = size;
    g_video[k].frame = g_frame;
}

void bpr_backend_report(void) {
    if (!g_dev) return;
    SDL_LockMutex(g_pipe_mu);       /* the start-up thread may still be adding */
    const int npipes = g_npipes, warmed = g_warmed;
    const uint64_t pipe_ns = g_pipe_ns, pipe_worst = g_pipe_worst, warm_ns = g_warm_ns;
    SDL_UnlockMutex(g_pipe_mu);
    fprintf(stderr, "bpr: %d targets, %d pipelines (%.1f ms making them while drawing, %.1f ms the slowest; %d of %d listed made at start in %.1f ms); not drawn: %llu textures; "
            "%llu primitives drawn in software (mip levels past 1024 texels; past a target's stride as wide as it, behind the eye or with depth of another stride); "
            "%llu runs read their target; %llu pictures copied back to VRAM (%llu pixels unlike the software's); "
            "%llu depth buffers copied back (%llu pixels unlike the software's); %llu syncs for a target drawn over another's bytes; "
            "%llu textures, %llu new layouts and %llu depth buffers taken from the GPU instead, %llu VRAM pages read back after; "
            "%llu pack images let go for the budget; %.1f s waiting on read-backs (%.1f s for depth; %.1f ms in the worst frame)\n",
            g_nt, npipes, (double)pipe_ns / 1e6, (double)pipe_worst / 1e6, warmed, g_nwarm, (double)warm_ns / 1e6,
            (unsigned long long)g_untextured, (unsigned long long)g_soft,
            (unsigned long long)g_dreads, (unsigned long long)g_syncs, (unsigned long long)g_cmiss,
            (unsigned long long)g_zsyncs,
            (unsigned long long)g_zmiss, (unsigned long long)g_taken, (unsigned long long)g_from_gpu, (unsigned long long)g_relaid, (unsigned long long)g_zpacked, (unsigned long long)g_vm_read,
            (unsigned long long)g_img_evicted, (double)g_dl_ns / 1e9, (double)g_zdl_ns / 1e9, (double)g_dl_worst / 1e6);
    if (g_smooth)
        fprintf(stderr, "bpr: frames in between: %u frames kept, %u of them repaint only part, "
                "%u drawn again from the picture before; %u buffers renewed\n", g_cuts, g_part, g_from_base, g_renewed);
}

const psp_render_backend bpr_backend = {
    "baiser", bpr_init, bpr_shutdown, bpr_set_target, bpr_draw, bpr_finish, bpr_present, bpr_vram_access, bpr_video
};
