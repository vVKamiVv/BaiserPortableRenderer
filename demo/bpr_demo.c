/* SPDX-License-Identifier: MPL-2.0 */
/* bpr_demo: an original scene drawn through BaiserPortableRenderer, headless, saved frame by
 * frame. No game is involved: the scene's geometry and textures are made here, and each
 * primitive goes to the backend as psprecomp's GE interpreter would hand it over (transformed
 * vertices through psp_project, fog from psp_fog, texels in guest RAM).
 *
 * The scene: a sky with a low sun, a stone floor with mip levels and fog to the horizon, a pool
 * of light under a spinning crystal with a see-through shell, a ring of lit panels turning
 * around it, and glowing particles added on top. The camera circles it once in `frames`.
 *
 *   bpr_demo <out folder> [--frames N] [--scale N] [--msaa N] [--aniso N] [--wide A] [--upscale N] [--post LIST] [--shot WxH] [--full] [--paths] [--pack DIR] [--dump DIR] [--audio WAV] [--pipes FILE]
 *   bpr_demo --textures <folder>
 *
 * Each frame is saved as gNNNN.ppm, as the GPU drew it (480 x 272 times the scale; --wide A,
 * widescreen at aspect A such as 2.37, stretched to it: bpr_backend_widescreen). --upscale N
 * draws the textures N times larger through the upscaling filter (bpr_backend_upscale).
 * Under BPR_CHECK=1, sNNNN.ppm is the software rasterizer's frame too, read from VRAM. --post LIST
 * (comma-separated fxaa, sharpen[=0..1], crt, lcd) sets bpr_window_post, and wNNNN.ppm is the
 * picture as the window would show it at --shot's size (1920x1080 by default):
 * bpr_window_screenshot. --textures
 * writes the scene's textures as PAM files, as the scene uses them (NAME_lo.pam) and eight
 * times larger (NAME_hi.pam), for making a texture pack (tools/demo_pack.py).
 *
 * --audio WAV: the geometry-aware reverb (bpr_backend_room). For the second half of the loop
 * a hall closes round the scene; a ping every half second goes through the reverb, and the
 * sound (44.1 kHz stereo) is saved as WAV. The room and the reverb's level in each half are
 * printed. */

#include "bpr/bpr.h"
#include "bpr/platform.h"
#include "psprecomp/mem.h"
#include "psprecomp/render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265f
#define FB 0x04000000u
#define ZBUF 0x04088000u
#define TEX_FLOOR 0x08900000u   /* 64 x 64 and its levels: 32, 16, 8 */
#define TEX_PANEL 0x08910000u   /* 32 x 32 */
#define TEX_GLOW 0x08918000u    /* 32 x 32, with alpha */
#define OFF 0x040D0000u         /* --paths: a 64 x 64 picture drawn off screen, after the depth buffer */

#define NEAR 1.3f               /* nearer than this, a triangle is left out (the depth range) */
#define FOG_NEAR 8.0f
#define FOG_FAR 34.0f

static const uint32_t SKY_TOP = 0xFF3C1810, HORIZON = 0xFF6A96F0;  /* ABGR: navy, warm orange */

/* ---- textures ------------------------------------------------------------------------------ */

static uint32_t rgba(float r, float g, float b, float a) {
    const int c[4] = { (int)(r + 0.5f), (int)(g + 0.5f), (int)(b + 0.5f), (int)(a + 0.5f) };
    uint32_t o = 0;
    for (int i = 0; i < 4; i++) o |= (uint32_t)(c[i] < 0 ? 0 : c[i] > 255 ? 255 : c[i]) << (8 * i);
    return o;
}

static float hash2(int x, int y, int s) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + (uint32_t)s * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xFFFFFF) / 16777216.0f;
}

/* Value noise that tiles every `period` cells. */
static float vnoise(float x, float y, int period, int s) {
    const int x0 = (int)floorf(x), y0 = (int)floorf(y);
    const float fx = x - (float)x0, fy = y - (float)y0;
    const float sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
#define H(i, j) hash2(((x0 + (i)) % period + period) % period, ((y0 + (j)) % period + period) % period, s)
    const float a = H(0, 0) + (H(1, 0) - H(0, 0)) * sx, b = H(0, 1) + (H(1, 1) - H(0, 1)) * sx;
#undef H
    return a + (b - a) * sy;
}

/* Octaves of value noise over u, v in 0..1, tiling: finer octaves show only at higher sizes. */
static float fbm(float u, float v, int base, int octaves, int s) {
    float sum = 0, amp = 0.5f, norm = 0;
    for (int o = 0, p = base; o < octaves; o++, p *= 2, amp *= 0.5f) {
        sum += vnoise(u * (float)p, v * (float)p, p, s + o) * amp;
        norm += amp;
    }
    return sum / norm;
}

static float smooth(float a, float b, float x) {
    const float t = x <= a ? 0 : x >= b ? 1 : (x - a) / (b - a);
    return t * t * (3 - 2 * t);
}

/* Stone tiles, two by two, with mortar, bevelled edges and grain. */
static uint32_t floor_texel(float u, float v, int size) {
    const float tu = u * 2, tv = v * 2;
    const int ix = (int)tu, iy = (int)tv;
    const float fu = tu - (float)ix, fv = tv - (float)iy;
    const float d = fminf(fminf(fu, 1 - fu), fminf(fv, 1 - fv));
    const float tone = 0.78f + 0.3f * hash2(ix, iy, 7);
    const int oct = size >= 256 ? 6 : 4;
    const float grain = fbm(u, v, 8, oct, 11), spots = fbm(u, v, 32, oct - 1, 23);
    float r = 150 * tone, g = 138 * tone, b = 124 * tone;
    const float k = 0.75f + 0.5f * grain - 0.25f * smooth(0.6f, 0.8f, spots);
    r *= k; g *= k; b *= k;
    const float bevel = smooth(0.03f, 0.10f, d);                      /* darker toward the mortar */
    const float lit = fu < fv ? 1.08f : 0.94f;                          /* light from one side */
    const float m = smooth(0.025f, 0.04f, d);                          /* 0 in the mortar */
    const float shade = (0.55f + 0.45f * bevel) * (d < 0.10f ? lit : 1);
    return rgba((r * shade) * m + 46 * (1 - m), (g * shade) * m + 40 * (1 - m), (b * shade) * m + 36 * (1 - m), 255);
}

/* A tech panel: a steel frame with rivets, a dark inset with a cyan grid and a glowing diamond. */
static uint32_t panel_texel(float u, float v, int size) {
    const float frame = fminf(fminf(u, 1 - u), fminf(v, 1 - v));
    const float scratch = fbm(u, v, 4, size >= 128 ? 6 : 3, 41);
    if (frame < 0.12f) {
        const float hi = u + v < 1 ? 1.15f : 0.8f;                      /* bevel: lit top-left */
        float c = (82 + 40 * scratch) * (frame < 0.03f ? 0.7f : hi);
        for (int i = 0; i < 4; i++) {                                    /* rivets */
            const float rx = (i & 1) ? 0.94f : 0.06f, ry = (i & 2) ? 0.94f : 0.06f;
            const float rd = sqrtf((u - rx) * (u - rx) + (v - ry) * (v - ry));
            if (rd < 0.035f) c = 180 - 1600 * rd;
        }
        return rgba(c, c * 1.04f, c * 1.12f, 255);
    }
    const float gu = fabsf(fmodf(u * 4, 1) - 0.5f), gv = fabsf(fmodf(v * 4, 1) - 0.5f);
    const float grid = 1 - smooth(0.44f, 0.49f, fmaxf(gu, gv));
    const float dia = fabsf(u - 0.5f) + fabsf(v - 0.5f);
    const float glow = 1 - smooth(0.12f, 0.22f, dia);
    const float core = 1 - smooth(0.0f, 0.12f, dia);
    float r = 22 + 18 * scratch, g = 26 + 18 * scratch, b = 36 + 22 * scratch;
    r += 20 * (1 - grid); g += 150 * (1 - grid); b += 170 * (1 - grid);
    r += 40 * glow + 200 * core; g += 200 * glow + 55 * core; b += 230 * glow + 25 * core;
    return rgba(r, g, b, 255);
}

/* A soft round glow, white at the centre, its alpha falling to 0 at the edge. */
static uint32_t glow_texel(float u, float v, int size) {
    (void)size;
    const float d = sqrtf((u - 0.5f) * (u - 0.5f) + (v - 0.5f) * (v - 0.5f)) * 2;
    const float a = d >= 1 ? 0 : (1 - d) * (1 - d) * (1 - d * 0.5f);
    return rgba(255, 255, 255, 255 * a);
}

typedef uint32_t (*texel_fn)(float u, float v, int size);

/* size x size texels, each the mean of 4 x 4 samples. */
static uint32_t *make_texture(texel_fn fn, int size) {
    uint32_t *px = malloc((size_t)size * size * 4);
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            float acc[4] = { 0, 0, 0, 0 };
            for (int j = 0; j < 4; j++)
                for (int i = 0; i < 4; i++) {
                    const uint32_t c = fn(((float)x + (i + 0.5f) / 4) / (float)size,
                                          ((float)y + (j + 0.5f) / 4) / (float)size, size);
                    for (int k = 0; k < 4; k++) acc[k] += (float)((c >> (8 * k)) & 0xFF);
                }
            px[y * size + x] = rgba(acc[0] / 16, acc[1] / 16, acc[2] / 16, acc[3] / 16);
        }
    return px;
}

/* A level half the size: 2 x 2 means. */
static uint32_t *half(const uint32_t *px, int size) {
    const int h = size / 2;
    uint32_t *o = malloc((size_t)h * h * 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < h; x++) {
            float acc[4] = { 0, 0, 0, 0 };
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++)
                    for (int k = 0; k < 4; k++) acc[k] += (float)((px[(2 * y + j) * size + 2 * x + i] >> (8 * k)) & 0xFF);
            o[y * h + x] = rgba(acc[0] / 4, acc[1] / 4, acc[2] / 4, acc[3] / 4);
        }
    return o;
}

static void put(uint32_t addr, const uint32_t *px, int size) {
    uint8_t *p = psp_mem_ptr(addr, (uint32_t)size * size * 4);
    if (p) memcpy(p, px, (size_t)size * size * 4);
}

static void write_pam(const char *path, const uint32_t *px, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", w, h);
    fwrite(px, 4, (size_t)w * h, f);    /* little-endian RGBA8: R, G, B, A in memory order */
    fclose(f);
}

static void write_ppm(const char *path, const uint32_t *px, int w, int h, int stride) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    uint8_t *row = malloc((size_t)w * 3);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const uint32_t c = px[(size_t)y * stride + x];
            row[x * 3] = (uint8_t)c;
            row[x * 3 + 1] = (uint8_t)(c >> 8);
            row[x * 3 + 2] = (uint8_t)(c >> 16);
        }
        fwrite(row, 3, (size_t)w, f);
    }
    free(row);
    fclose(f);
}

static const struct { const char *name; texel_fn fn; int size; } TEXTURES[3] = {
    { "floor", floor_texel, 64 }, { "panel", panel_texel, 32 }, { "glow", glow_texel, 32 } };

static int write_textures(const char *dir) {
    char path[600];
    for (int i = 0; i < 3; i++) {
        for (int hi = 0; hi < 2; hi++) {
            const int size = TEXTURES[i].size * (hi ? 8 : 1);
            uint32_t *px = make_texture(TEXTURES[i].fn, size);
            snprintf(path, sizeof path, "%s/%s_%s.pam", dir, TEXTURES[i].name, hi ? "hi" : "lo");
            write_pam(path, px, size, size);
            free(px);
        }
    }
    return 0;
}

static void write_wav(const char *path, const int16_t *s, int frames) {
    FILE *fp = fopen(path, "wb");
    if (!fp) { fprintf(stderr, "bpr_demo: can't write %s\n", path); return; }
    const uint32_t data = (uint32_t)frames * 4, rate = 44100, bytes = rate * 4;
    fwrite("RIFF", 1, 4, fp);
    const uint32_t riff = 36 + data;
    fwrite(&riff, 4, 1, fp);
    fwrite("WAVEfmt ", 1, 8, fp);
    const uint32_t fmt_len = 16;
    const uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
    fwrite(&fmt_len, 4, 1, fp);
    fwrite(&pcm, 2, 1, fp);
    fwrite(&ch, 2, 1, fp);
    fwrite(&rate, 4, 1, fp);
    fwrite(&bytes, 4, 1, fp);
    fwrite(&align, 2, 1, fp);
    fwrite(&bits, 2, 1, fp);
    fwrite("data", 1, 4, fp);
    fwrite(&data, 4, 1, fp);
    fwrite(s, 4, (size_t)frames, fp);
    fclose(fp);
}

/* ---- the scene ----------------------------------------------------------------------------- */

typedef struct { float x, y, z; } vec3;
static vec3 v3(float x, float y, float z) { vec3 r = { x, y, z }; return r; }
static vec3 add(vec3 a, vec3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static vec3 sub(vec3 a, vec3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static vec3 mul(vec3 a, float k) { return v3(a.x * k, a.y * k, a.z * k); }
static float dot(vec3 a, vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static vec3 cross(vec3 a, vec3 b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static vec3 norm(vec3 a) { return mul(a, 1.0f / sqrtf(dot(a, a))); }

/* The camera: view space is x right, y up, z forward (the clip w). */
static vec3 g_eye, g_right, g_up, g_fwd;
static int g_audio, g_hall;             /* --audio; the hall is up */
static int g_paths;                     /* --paths: also draw through a view with no GPU target, and gpu_paths */
static const float FX = 1.30f;                  /* 1 / tan(75 degrees / 2) */
static psp_xform g_xf;

static vec3 to_view(vec3 p) {
    const vec3 d = sub(p, g_eye);
    return v3(dot(d, g_right), dot(d, g_up), dot(d, g_fwd));
}

/* The camera as the GE's view matrix (column by column, translation last): view space is
 * (right, up, forward) from the eye. The world matrix stays identity. */
static void set_view(void) {
    const vec3 b[3] = { g_right, g_up, g_fwd };
    for (int e = 0; e < 3; e++) {
        g_xf.view[e] = b[e].x;
        g_xf.view[3 + e] = b[e].y;
        g_xf.view[6 + e] = b[e].z;
        g_xf.view[9 + e] = -dot(g_eye, b[e]);
    }
}

/* A transformed vertex at world position p, as the GE hands one over: pos is p, and g_xf's
 * view takes it to view space, so a redraw through g_xf (and the reverb's world) gets the same
 * place. */
static psp_vertex xv(vec3 p, float u, float v, uint32_t c) {
    const vec3 q = to_view(p);
    psp_vertex o;
    memset(&o, 0, sizeof o);
    o.pos[0] = p.x;
    o.pos[1] = p.y;
    o.pos[2] = p.z;
    o.clip[0] = FX * q.x;
    o.clip[1] = FX * 240.0f / 136.0f * q.y;
    o.clip[2] = 0.2f * q.z + 0.9f;
    o.clip[3] = q.z;
    o.behind = !psp_project(&g_xf, o.clip, &o);
    o.w = q.z;
    o.u = u;
    o.v = v;
    o.rgba = c;
    o.fog = psp_fog(&g_xf, q.z);
    o.q = 1.0f;
    return o;
}

static psp_vertex sv(float x, float y, float z, float u, float v, uint32_t c) {     /* through mode */
    psp_vertex o;
    memset(&o, 0, sizeof o);
    o.x = (int)(x * 16);
    o.y = (int)(y * 16);
    o.z = z;
    o.u = u;
    o.v = v;
    o.rgba = c;
    o.fog = 1.0f;
    o.q = 1.0f;
    return o;
}

static psp_draw_state base(void) {
    psp_draw_state st;
    memset(&st, 0, sizeof st);
    st.gouraud = 1;
    st.sc_x1 = 479;
    st.sc_y1 = 271;
    st.maxz = 65535;
    st.zaddr = ZBUF;
    st.zbw = 512;
    return st;
}

static psp_draw_state textured(uint32_t addr, int size) {
    psp_draw_state st = base();
    st.tex_enable = 1;
    st.tex_addr = addr;
    st.tex_bw = st.tex_w = st.tex_h = size;
    st.tex_fmt = PSP_TPSM_8888;
    st.tex_min_linear = st.tex_mag_linear = 1;
    st.tex_func = 0;                    /* modulate by the vertex colour */
    st.tex_alpha = 1;
    st.tex_mip_addr[0] = addr;
    st.tex_mip_bw[0] = st.tex_mip_w[0] = st.tex_mip_h[0] = size;
    return st;
}

static uint32_t shade(float r, float g, float b, float a) { return rgba(r * 255, g * 255, b * 255, a * 255); }

/* Triangles nearer than NEAR are left out: the scene keeps them off screen. */
static void tri(const psp_draw_state *st, psp_vertex a, psp_vertex b, psp_vertex c) {
    /* A corner too near or behind the eye: handed over all the same, marked behind, as the GE's
     * are (nothing is drawn of it; the reverb's world still has it). */
    a.behind |= a.w < NEAR;
    b.behind |= b.w < NEAR;
    c.behind |= c.w < NEAR;
    const psp_vertex v[3] = { a, b, c };
    psp_draw_state x = *st;     /* with their transform, as the GE's are: fog, and the reverb's room */
    x.xf = &g_xf;
    bpr_backend.draw(PSP_PRIM_TRIANGLES, v, 3, &x);
}

static void quad(const psp_draw_state *st, psp_vertex a, psp_vertex b, psp_vertex c, psp_vertex d) {
    tri(st, a, b, c);
    tri(st, a, c, d);
}

static const vec3 CRYSTAL = { 0, 2.7f, 0 };

/* The light at a floor point: the warm sky, and cyan from the crystal above it. */
static uint32_t floor_light(vec3 p) {
    const float d2 = p.x * p.x + p.z * p.z;
    const float pool = expf(-d2 / 22.0f);
    return shade(0.62f + 0.25f * pool, 0.58f + 0.62f * pool, 0.55f + 0.75f * pool, 1);
}

/* --paths, on the GPU's side: a picture drawn off screen, dithered past its stride (into the next
 * rows, as the PSP goes on), and then used as a texture (packed and decoded by compute shaders), a
 * texture over the picture and the depth buffer (depth packed by compute where the GPU can sample
 * it), blends the fixed function can't do (absolute difference, a logic op), which read their
 * target in the shader, and a projected texture with a corner past the projector's horizon
 * (q < 0). main reads the depth buffer back after. */
static void gpu_paths(float t) {
    bpr_backend.set_target(OFF, 64, 3);
    psp_draw_state o = base();
    o.sc_x1 = o.sc_y1 = 63;
    o.zaddr = 0;
    o.zbw = 0;
    psp_draw_state oc = o;
    oc.clear = oc.clear_color = oc.clear_alpha = 1;
    const psp_vertex ov[2] = { sv(0, 0, 0, 0, 0, 0xFF301008), sv(64, 64, 0, 0, 0, 0xFF301008) };
    bpr_backend.draw(PSP_PRIM_SPRITES, ov, 2, &oc);
    const float a = 2 * PI * t;
    psp_vertex q[4];
    for (int i = 0; i < 4; i++) {
        const float c = cosf(a + i * PI / 2), d = sinf(a + i * PI / 2);
        static const uint32_t COL[4] = { 0xFF20C0FF, 0xFFFF6040, 0xFF40FF80, 0xFFF0F0F0 };
        q[i] = sv(32 + 26 * c, 32 + 26 * d, 0, 0, 0, COL[i]);
    }
    bpr_backend.draw(PSP_PRIM_TRIANGLE_FAN, q, 4, &o);
    psp_draw_state ow = o;              /* past the stride: x - 64, a row down */
    ow.sc_x1 = 191;
    ow.dither = 1;
    static const int8_t DITHER[16] = { -4, 0, -3, 1, 2, -2, 3, -1, -3, 1, -4, 0, 3, -1, 2, -2 };
    memcpy(ow.dither_matrix, DITHER, sizeof DITHER);
    const float wx = 40 + 30 * sinf(a);  /* narrower than the stride: wider, the software draws it */
    const psp_vertex wv[4] = { sv(wx, 36, 0, 0, 0, 0xFF60E0E0), sv(wx + 48, 36, 0, 0, 0, 0xFFE060E0),
                               sv(wx, 48, 0, 0, 0, 0xFFE0E060), sv(wx + 48, 48, 0, 0, 0, 0xFF6060E0) };
    bpr_backend.draw(PSP_PRIM_TRIANGLE_STRIP, wv, 4, &ow);
    bpr_backend.set_target(FB, 512, 3);

    psp_draw_state pic = textured(OFF, 64);             /* the picture, as a texture */
    const psp_vertex pv[2] = { sv(404, 8, 0, 0, 0, 0xFFFFFFFF), sv(468, 72, 0, 64, 64, 0xFFFFFFFF) };
    bpr_backend.draw(PSP_PRIM_SPRITES, pv, 2, &pic);

    /* The frame's last 16 rows and the 240 after them, as one 64 x 256 texture: the depth buffer
     * packed in beside the picture (a texel row reads the left 128 pixels of every other depth
     * row), and the picture drawn off screen after it. */
    psp_draw_state dz = textured(FB + 256u * 512u * 4u, 64);
    dz.tex_bw = dz.tex_mip_bw[0] = 512;
    dz.tex_h = dz.tex_mip_h[0] = 256;
    dz.tex_min_linear = dz.tex_mag_linear = 0;
    dz.tex_alpha = 0;
    const psp_vertex zv[2] = { sv(404, 80, 0, 0, 0, 0xFFFFFFFF), sv(468, 144, 0, 64, 256, 0xFFFFFFFF) };
    bpr_backend.draw(PSP_PRIM_SPRITES, zv, 2, &dz);

    psp_draw_state ab = base();                         /* absolute difference, writing depth */
    ab.ztest = ab.zwrite = 1;                           /* depth newer than the texture's pack: main reads it back */
    ab.zfunc = 1;                                       /* always (the GE writes depth only with its test on) */
    ab.blend = 1;
    ab.blend_op = 5;
    ab.blend_src = ab.blend_dst = 10;
    ab.blend_sfix = ab.blend_dfix = 0xFFFFFF;
    const psp_vertex av[2] = { sv(12, 200, 40000, 0, 0, 0xFF80C0E0), sv(92, 260, 40000, 0, 0, 0xFF80C0E0) };
    bpr_backend.draw(PSP_PRIM_SPRITES, av, 2, &ab);

    psp_draw_state lx = base();                         /* XOR */
    lx.logic = 1;
    lx.logic_op = 6;
    const psp_vertex lv[2] = { sv(100, 200, 0, 0, 0, 0xFF5AA5F0), sv(180, 260, 0, 0, 0, 0xFF5AA5F0) };
    bpr_backend.draw(PSP_PRIM_SPRITES, lv, 2, &lx);

    psp_draw_state pj = textured(TEX_FLOOR, 64);       /* projected: u / q, v / q per pixel */
    pj.tex_proj = 1;
    pj.zaddr = 0;
    pj.zbw = 0;
    psp_vertex pt[3] = { sv(196, 196, 0, 0, 0, 0xFFFFFFFF), sv(300, 204, 0, 64, 0, 0xFFF0D0B0),
                         sv(224, 266, 0, 0, 48, 0xFFB0D0F0) };
    const float pq[3] = { 1.0f, -0.5f + 0.25f * sinf(a), 2.0f };
    for (int i = 0; i < 3; i++) { pt[i].q = pq[i]; pt[i].u *= pq[i]; pt[i].v *= pq[i]; }
    bpr_backend.draw(PSP_PRIM_TRIANGLES, pt, 3, &pj);
}

/* --paths: an image drawn in strips, as PSP games draw movies: 4 triangle strips side by side,
 * each 16 pixels wide and a quarter of the texture, 1:1. With MSAA no seam may show where
 * they meet, and no fringe past the band's right and bottom edges (prims.c, tri()). */
static void strips(void) {
    psp_draw_state st = textured(TEX_FLOOR, 64);
    st.zaddr = 0;
    st.zbw = 0;
    for (int i = 0; i < 4; i++) {
        const float x = 200 + 16.0f * i, u = 16.0f * i;
        const psp_vertex q[4] = { sv(x, 20, 0, u, 0, 0xFFFFFFFF), sv(x + 16, 20, 0, u + 16, 0, 0xFFFFFFFF),
                                  sv(x, 84, 0, u, 64, 0xFFFFFFFF), sv(x + 16, 84, 0, u + 16, 64, 0xFFFFFFFF) };
        bpr_backend.draw(PSP_PRIM_TRIANGLE_STRIP, q, 4, &st);
    }
}

static void draw_frame(int f, int frames) {
    const float t = (float)f / (float)frames;  /* 0..1 over the loop */
    g_hall = g_audio && f >= frames / 2;
    const float ang = 2 * PI * t;
    g_eye = v3(13.5f * sinf(ang), 4.2f + 0.6f * sinf(2 * ang), -13.5f * cosf(ang));
    g_fwd = norm(sub(v3(0, 1.6f, 0), g_eye));
    g_right = norm(cross(v3(0, 1, 0), g_fwd));
    g_up = cross(g_fwd, g_right);
    set_view();

    bpr_backend.set_target(FB, 512, 3);
    psp_draw_state cl = base();                 /* clear colour, stencil and depth (0: far) */
    cl.clear = cl.clear_color = cl.clear_alpha = cl.clear_depth = 1;
    const psp_vertex clv[2] = { sv(0, 0, 0, 0, 0, HORIZON), sv(480, 272, 0, 0, 0, HORIZON) };
    bpr_backend.draw(PSP_PRIM_SPRITES, clv, 2, &cl);

    /* Sky: navy at the top to the horizon's orange, where a far point at eye height lands. */
    const vec3 flat = norm(v3(g_fwd.x, 0, g_fwd.z));
    const psp_vertex hz = xv(add(g_eye, mul(flat, 400)), 0, 0, 0);
    const float hy = hz.behind ? 136.0f : fminf(fmaxf((float)hz.y / 16.0f, 20.0f), 272.0f);
    psp_draw_state s = base();
    const psp_vertex sky[4] = { sv(0, 0, 0, 0, 0, SKY_TOP), sv(480, 0, 0, 0, 0, SKY_TOP),
                                sv(0, hy, 0, 0, 0, HORIZON), sv(480, hy, 0, 0, 0, HORIZON) };
    bpr_backend.draw(PSP_PRIM_TRIANGLE_STRIP, sky, 4, &s);
    if (g_paths) {  /* a badge through a 1024-wide view of the picture: no GPU target, the software alone draws it */
        bpr_backend.set_target(FB, 1024, 3);
        psp_draw_state b = base();
        b.sc_x1 = 1023;
        b.sc_y1 = 135;
        b.zaddr = 0;
        b.zbw = 0;
        const psp_vertex bv[2] = { sv(8, 4, 0, 0, 0, 0xFF2040E0), sv(120, 10, 0, 0, 0, 0xFF2040E0) };
        bpr_backend.draw(PSP_PRIM_SPRITES, bv, 2, &b);
        bpr_backend.set_target(FB, 512, 3);
    }

    /* The sun: a glow far away, added. */
    psp_draw_state glow = textured(TEX_GLOW, 32);
    glow.blend = 1;
    glow.blend_src = 2;                 /* source alpha */
    glow.blend_dst = 10;                /* fixed: all of the destination */
    glow.blend_dfix = 0xFFFFFF;
    const psp_vertex sun = xv(add(g_eye, norm(v3(0.6f, 0.08f, 1))), 0, 0, 0);
    if (!sun.behind) {
        const float sx = (float)sun.x / 16, sy = (float)sun.y / 16, r = 70;
        const psp_vertex sp[2] = { sv(sx - r, sy - r, 0, 0, 0, 0xFF60B0FF), sv(sx + r, sy + r, 0, 32, 32, 0xFF60B0FF) };
        bpr_backend.draw(PSP_PRIM_SPRITES, sp, 2, &glow);
    }

    /* The floor: 2 x 2 tiles, the texture once each, its levels chosen per primitive, fog. */
    psp_draw_state fl = textured(TEX_FLOOR, 64);
    fl.tex_levels = 3;
    fl.tex_mip_linear = 1;
    for (int l = 1; l <= 3; l++) {
        fl.tex_mip_addr[l] = fl.tex_mip_addr[l - 1] + (uint32_t)(64 >> (l - 1)) * (uint32_t)(64 >> (l - 1)) * 4;
        fl.tex_mip_bw[l] = fl.tex_mip_w[l] = fl.tex_mip_h[l] = 64 >> l;
    }
    fl.ztest = fl.zwrite = 1;
    fl.zfunc = 7;                       /* greater or equal: nearer is larger */
    fl.fog = 1;
    fl.fog_color = HORIZON & 0xFFFFFF;
    for (int z = -40; z < 40; z += 2)          /* past the fog: no edge before the horizon */
        for (int x = -40; x < 40; x += 2) {
            const vec3 p[4] = { v3((float)x, 0, (float)z), v3((float)x + 2, 0, (float)z), v3((float)x + 2, 0, (float)z + 2),
                                v3((float)x, 0, (float)z + 2) };
            quad(&fl, xv(p[0], 0, 0, floor_light(p[0])), xv(p[1], 64, 0, floor_light(p[1])),
                 xv(p[2], 64, 64, floor_light(p[2])), xv(p[3], 0, 64, floor_light(p[3])));
        }

    /* With --audio, the second half: a hall 40 x 40 m and 12 m high round the scene, in 2 m cells
     * (a cell with a corner behind the eye is left out). */
    if (g_hall) {
        psp_draw_state hw = base();
        hw.ztest = hw.zwrite = 1;
        hw.zfunc = 7;
        hw.fog = 1;
        hw.fog_color = HORIZON & 0xFFFFFF;
        for (int side = 0; side < 5; side++)
            for (int a = -20; a < 20; a += 2)
                for (int b = 0; b < (side < 4 ? 12 : 40); b += 2) {
                    vec3 p[4];
                    for (int k = 0; k < 4; k++) {
                        const float u = (float)a + (k == 1 || k == 2 ? 2 : 0), w = (float)b + (k >= 2 ? 2 : 0);
                        p[k] = side == 0 ? v3(u, w, 20) : side == 1 ? v3(u, w, -20) : side == 2 ? v3(20, w, u) :
                               side == 3 ? v3(-20, w, u) : v3(u, 12, w - 20);
                    }
                    const uint32_t c = side == 4 ? shade(0.30f, 0.28f, 0.32f, 1) : shade(0.45f, 0.40f, 0.36f, 1);
                    quad(&hw, xv(p[0], 0, 0, c), xv(p[1], 0, 0, c), xv(p[2], 0, 0, c), xv(p[3], 0, 0, c));
                }
    }

    /* A ring of panels, each a cube turning on its own, lit by the sun and the crystal. */
    psp_draw_state pn = textured(TEX_PANEL, 32);
    pn.ztest = pn.zwrite = 1;
    pn.zfunc = 7;
    pn.fog = 1;
    pn.fog_color = HORIZON & 0xFFFFFF;
    const vec3 sun_dir = norm(v3(0.6f, 0.7f, 1));
    static const int faces[6][4] = { { 0, 1, 3, 2 }, { 4, 6, 7, 5 }, { 0, 4, 5, 1 }, { 2, 3, 7, 6 }, { 0, 2, 6, 4 }, { 1, 5, 7, 3 } };
    for (int k = 0; k < 8; k++) {
        const float a = 2 * PI * ((float)k / 8 + t * 0.5f);
        const vec3 ctr = v3(6.5f * sinf(a), 1.3f + 0.45f * sinf(2 * PI * (2 * t + (float)k / 8)), 6.5f * cosf(a));
        const float ry = 2 * PI * (2 * t + (float)k / 5), rx = 0.5f + 0.3f * sinf(2 * PI * t + (float)k);
        vec3 c8[8];
        for (int i = 0; i < 8; i++) {
            vec3 q = v3((i & 1) ? 0.8f : -0.8f, (i & 2) ? 0.8f : -0.8f, (i & 4) ? 0.8f : -0.8f);
            q = v3(q.x, q.y * cosf(rx) - q.z * sinf(rx), q.y * sinf(rx) + q.z * cosf(rx));
            q = v3(q.x * cosf(ry) + q.z * sinf(ry), q.y, -q.x * sinf(ry) + q.z * cosf(ry));
            c8[i] = add(ctr, q);
        }
        for (int fc = 0; fc < 6; fc++) {
            const vec3 A = c8[faces[fc][0]], B = c8[faces[fc][1]], C = c8[faces[fc][2]], D = c8[faces[fc][3]];
            vec3 n = norm(cross(sub(B, A), sub(D, A)));
            const vec3 mid = mul(add(add(A, B), add(C, D)), 0.25f);
            if (dot(n, sub(mid, ctr)) < 0) n = mul(n, -1);
            if (dot(n, sub(g_eye, mid)) <= 0) continue;     /* facing away */
            const float sun_l = fmaxf(0, dot(n, sun_dir)), cr = fmaxf(0, dot(n, norm(sub(CRYSTAL, mid))));
            const uint32_t col = shade(0.30f + 0.75f * sun_l + 0.10f * cr, 0.30f + 0.55f * sun_l + 0.55f * cr,
                                       0.34f + 0.40f * sun_l + 0.70f * cr, 1);
            quad(&pn, xv(A, 0, 0, col), xv(B, 32, 0, col), xv(C, 32, 32, col), xv(D, 0, 32, col));
        }
    }

    /* The crystal: an octahedron turning, gouraud from violet at the foot to cyan at the top,
     * then a larger shell around it, half see-through, farthest faces first. */
    psp_draw_state cy = base();
    cy.ztest = cy.zwrite = 1;
    cy.zfunc = 7;
    for (int pass = 0; pass < 2; pass++) {
        const float sz = pass ? 1.75f : 1.15f, spin = 2 * PI * t * (pass ? -1 : 2);
        vec3 p[6] = { v3(0, 1.6f, 0), v3(0, -1.6f, 0), v3(1, 0, 0), v3(0, 0, 1), v3(-1, 0, 0), v3(0, 0, -1) };
        for (int i = 0; i < 6; i++) {
            const vec3 q = mul(p[i], sz);
            p[i] = add(CRYSTAL, v3(q.x * cosf(spin) + q.z * sinf(spin), q.y, -q.x * sinf(spin) + q.z * cosf(spin)));
        }
        int order[8];
        float depth[8];
        for (int i = 0; i < 8; i++) {
            const vec3 m = mul(add(add(p[i < 4 ? 0 : 1], p[2 + i % 4]), p[2 + (i + 1) % 4]), 1.0f / 3);
            depth[i] = to_view(m).z;
            order[i] = i;
        }
        for (int i = 1; i < 8; i++)
            for (int j = i; j > 0 && depth[order[j]] > depth[order[j - 1]]; j--) {
                const int tmp = order[j];
                order[j] = order[j - 1];
                order[j - 1] = tmp;
            }
        if (pass) {
            cy.blend = 1;
            cy.blend_src = 2;           /* source alpha */
            cy.blend_dst = 3;           /* one minus source alpha */
            cy.zwrite = 0;
        }
        const float alpha = pass ? 0.38f : 1;
        for (int o = 0; o < 8; o++) {
            const int i = order[o], tip = i < 4 ? 0 : 1;
            const vec3 a = p[tip], b = p[2 + i % 4], c = p[2 + (i + 1) % 4];
            const vec3 n = norm(cross(sub(b, a), sub(c, a)));
            const float l = 0.55f + 0.45f * fabsf(dot(n, sun_dir));
            const uint32_t top = shade(0.45f * l, 0.95f * l, 1.0f * l, alpha), foot = shade(0.75f * l, 0.30f * l, 1.0f * l, alpha);
            const uint32_t mid = shade(0.60f * l, 0.65f * l, 1.0f * l, alpha);
            tri(&cy, xv(a, 0, 0, tip ? foot : top), xv(b, 0, 0, mid), xv(c, 0, 0, mid));
        }
    }

    /* Particles rising round the crystal, added: sprites at their projected place and depth,
     * tested against the scene's depth but not written. */
    psp_draw_state pt = glow;
    pt.ztest = 1;
    pt.zfunc = 7;
    for (int i = 0; i < 90; i++) {
        const float a = 2 * PI * hash2(i, 1, 5), r = 1.2f + 4.2f * hash2(i, 2, 5);
        const float life = fmodf(hash2(i, 3, 5) + t * (float)(1 + i % 3), 1);
        const vec3 p = v3(r * sinf(a + t * 2 * PI), 0.2f + life * 6.5f, r * cosf(a + t * 2 * PI));
        const psp_vertex c = xv(p, 0, 0, 0);
        if (c.behind || c.w < NEAR) continue;
        const float fade = sinf(PI * life), rad = 0.22f * 240 * FX / c.w;
        const uint32_t col = (i & 1) ? shade(0.4f * fade, 0.9f * fade, 1.0f * fade, 1) : shade(1.0f * fade, 0.6f * fade, 0.25f * fade, 1);
        const float sx = (float)c.x / 16, sy = (float)c.y / 16;
        const psp_vertex sp[2] = { sv(sx - rad, sy - rad, c.z, 0, 0, col), sv(sx + rad, sy + rad, c.z, 32, 32, col) };
        bpr_backend.draw(PSP_PRIM_SPRITES, sp, 2, &pt);
    }
    if (g_paths) {
        gpu_paths(t);
        strips();
    }
    bpr_backend.finish();
    bpr_backend.present(FB, 512, 3);
}

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "--textures") == 0) return write_textures(argv[2]);
    if (argc < 2 || argv[1][0] == '-') {
        fprintf(stderr, "bpr_demo <out folder> [--frames N] [--scale N] [--msaa N] [--aniso N] [--wide A] [--upscale N] [--post LIST] [--shot WxH] [--full] [--paths] [--pack DIR] [--dump DIR] [--audio WAV] [--pipes FILE]\n"
                        "bpr_demo --textures <folder>\n");
        return 2;
    }
    const char *out = argv[1], *pack = NULL, *dump = NULL, *wav = NULL, *pipes = NULL, *post = NULL;
    int shot_w = 0, shot_h = 0;
    int frames = 150, scale = 1, msaa = 1, full = 0, aniso = 1;
    float wide = 0;
    int upscale = 0;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(a, "--full") == 0) { full = 1; continue; }
        if (strcmp(a, "--paths") == 0) { g_paths = 1; continue; }
        if (!v) { fprintf(stderr, "bpr_demo: %s wants a value\n", a); return 2; }
        if (strcmp(a, "--frames") == 0) frames = atoi(v);
        else if (strcmp(a, "--scale") == 0) scale = atoi(v);
        else if (strcmp(a, "--msaa") == 0) msaa = atoi(v);
        else if (strcmp(a, "--aniso") == 0) aniso = atoi(v);
        else if (strcmp(a, "--wide") == 0) wide = (float)atof(v);
        else if (strcmp(a, "--upscale") == 0) upscale = atoi(v);
        else if (strcmp(a, "--pack") == 0) pack = v;
        else if (strcmp(a, "--dump") == 0) dump = v;
        else if (strcmp(a, "--audio") == 0) wav = v;
        else if (strcmp(a, "--pipes") == 0) pipes = v;
        else if (strcmp(a, "--post") == 0) post = v;
        else if (strcmp(a, "--shot") == 0) { if (sscanf(v, "%dx%d", &shot_w, &shot_h) != 2) shot_w = shot_h = 0; }
        else { fprintf(stderr, "bpr_demo: unknown %s\n", a); return 2; }
        i++;
    }
    if (post) {
        const char *sh = strstr(post, "sharpen");
        bpr_window_post(strstr(post, "fxaa") != NULL, sh ? (sh[7] == '=' ? (float)atof(sh + 8) : 0.5f) : 0.0f,
                        strstr(post, "crt") ? BPR_LOOK_CRT : strstr(post, "lcd") ? BPR_LOOK_LCD : BPR_LOOK_NONE);
        if (!shot_w) { shot_w = 1920; shot_h = 1080; }
    }
    if (frames < 1 || scale < 1 || msaa < 1 || aniso < 1) { fprintf(stderr, "bpr_demo: --frames, --scale, --msaa and --aniso want 1 or more\n"); return 2; }
    const char *chk = getenv("BPR_CHECK");
    const int checked = chk && *chk && strcmp(chk, "0") != 0;

    if (psp_mem_init() != 0) return 1;
    uint32_t *lv = make_texture(floor_texel, 64);
    uint32_t addr = TEX_FLOOR;
    for (int size = 64; size >= 8; size /= 2) {
        put(addr, lv, size);
        addr += (uint32_t)size * size * 4;
        uint32_t *next = size > 8 ? half(lv, size) : NULL;
        free(lv);
        lv = next;
    }
    uint32_t *px = make_texture(panel_texel, 32);
    put(TEX_PANEL, px, 32);
    free(px);
    px = make_texture(glow_texel, 32);
    put(TEX_GLOW, px, 32);
    free(px);

    memset(&g_xf, 0, sizeof g_xf);
    g_xf.world[0] = g_xf.world[4] = g_xf.world[8] = 1;
    g_xf.view[0] = g_xf.view[4] = g_xf.view[8] = 1;
    g_xf.proj[0] = FX;
    g_xf.proj[5] = FX * 240.0f / 136.0f;
    g_xf.proj[10] = 0.2f;               /* clip z = 0.2 w + 0.9: depth 0.2 + 0.9 / w */
    g_xf.proj[11] = 1;
    g_xf.proj[14] = 0.9f;
    g_xf.xscale = 240;
    g_xf.yscale = -136;
    g_xf.zscale = 32000;
    g_xf.xpos = 240;
    g_xf.ypos = 136;
    g_xf.zpos = 32768;
    g_xf.fog_end = -FOG_FAR;
    g_xf.fog_slope = -1.0f / (FOG_FAR - FOG_NEAR);

    bpr_backend_options(scale, msaa, full);
    bpr_backend_anisotropy(aniso);
    bpr_backend_widescreen(wide);
    bpr_backend_upscale(upscale);
    if (pack || dump) bpr_backend_textures(pack, dump);
    if (pipes) bpr_backend_pipeline_cache(pipes);
    g_audio = wav != NULL;
    if (g_audio && frames > 1000000) { fprintf(stderr, "bpr_demo: --audio takes up to 1000000 frames\n"); return 2; }
    if (g_audio) bpr_backend_room(1.0f);        /* the scene's units are metres */
    enum { RATE = 44100, BLOCK = RATE / 60 };   /* a frame's sound at 60 frames a second */
    int16_t *snd = g_audio ? calloc((size_t)frames * BLOCK * 2, sizeof *snd) : NULL;
    double wet_e[2] = { 0, 0 };
    long wet_n[2] = { 0, 0 };
    if (g_audio && !snd) return 1;
    if (bpr_backend.init(480, 272) != 0) { fprintf(stderr, "bpr_demo: no GPU\n"); return 1; }
    psp_render_use(&bpr_backend);

    char path[600];
    int missing = 0;
    for (int f = 0; f < frames; f++) {
        draw_frame(f, frames);
        if (g_audio) {      /* a ping every half second: dry into the mix, and sent to the reverb */
            int16_t send[BLOCK * 2], wet[BLOCK * 2];
            for (int i = 0; i < BLOCK; i++) {
                const float ts = (float)((f % 30) * BLOCK + i) / RATE;   /* since the ping */
                const int16_t p = (int16_t)(12000.0f * sinf(2 * PI * 880 * ts) * expf(-ts / 0.03f));
                send[2 * i] = send[2 * i + 1] = p;
            }
            memset(wet, 0, sizeof wet);
            bpr_reverb(send, wet, BLOCK, RATE);
            int16_t *o = snd + (size_t)f * BLOCK * 2;
            for (int i = 0; i < BLOCK * 2; i++) {
                const int m = send[i] + wet[i];
                o[i] = (int16_t)(m > 32767 ? 32767 : m < -32768 ? -32768 : m);
                if (f % 30 >= 12) {      /* the tail: 0.2 to 0.5 s after the ping, dry long gone */
                    wet_e[g_hall] += (double)wet[i] * wet[i];
                    wet_n[g_hall]++;
                }
            }
            if (f == frames / 4 || f == frames * 3 / 4) {
                const bpr_room r = bpr_backend_room_now();
                printf("frame %d (%s): room %.1f m, %.0f%% open, decay %.2f s\n", f, g_hall ? "hall" : "open field",
                       r.size, r.open * 100, r.decay);
            }
        }
        if (g_paths) psp_render_vram_access(ZBUF, 512u * 272u * 2u, 0);   /* the CPU reads depth: it comes back */
        int w, h;
        uint32_t *shot = bpr_backend_screenshot(&w, &h);
        if (shot) {
            snprintf(path, sizeof path, "%s/g%04d.ppm", out, f);
            write_ppm(path, shot, w, h, w);
            free(shot);
        } else missing++;
        uint32_t *win = shot_w > 0 && shot_h > 0 ? bpr_window_screenshot(shot_w, shot_h) : NULL;
        if (win) {
            snprintf(path, sizeof path, "%s/w%04d.ppm", out, f);
            write_ppm(path, win, shot_w, shot_h, shot_w);
            free(win);
        }
        if (checked) {                  /* VRAM holds the software rasterizer's frame */
            psp_render_vram_access(FB, 512u * 272u * 4u, 0);
            const uint32_t *vram = psp_mem_ptr(FB, 512u * 272u * 4u);
            snprintf(path, sizeof path, "%s/s%04d.ppm", out, f);
            if (vram) write_ppm(path, vram, 480, 272, 512);
        }
    }
    bpr_backend.shutdown();    /* waits for the pipeline list's thread */
    bpr_backend_report();
    if (g_audio) {
        write_wav(wav, snd, frames * BLOCK);
        printf("reverb tail (RMS 0.2 to 0.5 s after a ping): open field %.1f, hall %.1f\n",
               wet_n[0] ? sqrt(wet_e[0] / (double)wet_n[0]) : 0.0, wet_n[1] ? sqrt(wet_e[1] / (double)wet_n[1]) : 0.0);
        free(snd);
    }
    if (missing) fprintf(stderr, "bpr_demo: %d frames had no GPU picture\n", missing);
    return missing ? 1 : 0;
}
