// SPDX-License-Identifier: MPL-2.0
// The GE's per-pixel work, as psprecomp's software rasterizer does it
// (its src/render.c, fragment()): texture function, alpha test, fog, dither and
// the framebuffer format, in the same integer steps, so a GPU frame can be
// compared with a software one pixel for pixel. Depth test and most blending
// are the GPU's fixed function; the depth they test is the software's, rounded
// here, and a source factor that needs no destination is applied here, with the
// software's rounding. What the fixed function can't do exactly (a blend on a
// 16-bit target, dither under it, absolute difference, the stencil, logic ops,
// part of a channel masked) reads the target here instead (F_DREAD, dread()).
//
// Built by tools/shaders.py into DXIL (Direct3D 12) and SPIR-V (Vulkan).
// Bindings follow SDL's GPU conventions: fragment sampled textures, then
// storage buffers, in set / space 2; fragment uniforms in set / space 3.

struct VSIn {
    [[vk::location(0)]] float4 pos : TEXCOORD0;   // clip space
    [[vk::location(1)]] float4 col : TEXCOORD1;   // 0..255 per channel
    [[vk::location(2)]] float4 uvf : TEXCOORD2;   // u, v (texels), fog, bilinear
    [[vk::location(3)]] float2 swq : TEXCOORD3;   // w, for slope mode's level per pixel; projection's q (lin's bit 9)
    // A triangle as the software takes it (prims.h's bpr_exact), the same at its three vertices.
    [[vk::location(4)]] uint4 e0 : TEXCOORD4;     // a.x, a.y, b.x, b.y (12.4)
    [[vk::location(5)]] uint4 e1 : TEXCOORD5;     // c.x, c.y, 1 / area, flags
    [[vk::location(6)]] uint4 e2 : TEXCOORD6;     // colours, texture projection's q of a
    [[vk::location(7)]] float4 e3 : TEXCOORD7;    // depth, w of a
    [[vk::location(8)]] float4 e4 : TEXCOORD8;    // fog, w of b
    [[vk::location(9)]] float4 e5 : TEXCOORD9;    // u, w of c
    [[vk::location(10)]] float4 e6 : TEXCOORD10;  // v, q of b
    [[vk::location(11)]] float4 e7 : TEXCOORD11;  // 1 / w, q of c
};

struct VSOut {
    float4 pos : SV_Position;
    [[vk::location(0)]] noperspective float4 col : TEXCOORD0;   // the GE doesn't correct colour
    [[vk::location(1)]] float2 uv : TEXCOORD1;                  // ...but does texture coordinates
    [[vk::location(2)]] noperspective float fog : TEXCOORD2;
    [[vk::location(3)]] nointerpolation float lin : TEXCOORD3;  // the software's sampling choice (prims.h)
    [[vk::location(4)]] noperspective float z : TEXCOORD4;      // depth, 0..65535, screen-linear as the software's
    [[vk::location(5)]] noperspective float sw : TEXCOORD5;     // w, screen-linear as the software takes it
    [[vk::location(6)]] nointerpolation uint4 e0 : TEXCOORD6;
    [[vk::location(7)]] nointerpolation uint4 e1 : TEXCOORD7;
    [[vk::location(8)]] nointerpolation uint4 e2 : TEXCOORD8;
    [[vk::location(9)]] nointerpolation float4 e3 : TEXCOORD9;
    [[vk::location(10)]] nointerpolation float4 e4 : TEXCOORD10;
    [[vk::location(11)]] nointerpolation float4 e5 : TEXCOORD11;
    [[vk::location(12)]] nointerpolation float4 e6 : TEXCOORD12;
    [[vk::location(13)]] nointerpolation float4 e7 : TEXCOORD13;
    [[vk::location(14)]] float pq : TEXCOORD14;                 // projection's q, as uv (lin's bit 9)
};

VSOut vs_main(VSIn i) {
    VSOut o;
    o.pos = i.pos;
    o.col = i.col;
    o.uv = i.uvf.xy;
    o.fog = i.uvf.z;
    o.lin = i.uvf.w;
    o.sw = i.swq.x;
    o.pq = i.swq.y;
    o.e0 = i.e0; o.e1 = i.e1; o.e2 = i.e2; o.e3 = i.e3;
    o.e4 = i.e4; o.e5 = i.e5; o.e6 = i.e6; o.e7 = i.e7;
    o.z = i.pos.z / i.pos.w * 65535.0;
    return o;
}

// The target as the draws before this one left it (F_DREAD), copied by backend.c's draw_all.
[[vk::combinedImageSampler]][[vk::binding(0, 2)]] Texture2D<float4> D : register(t0, space2);
[[vk::combinedImageSampler]][[vk::binding(0, 2)]] SamplerState DS : register(s0, space2);

// Decoded texels, 0xAABBGGRR, tex_w x tex_h. Raw, as SDL's Direct3D 12 views a storage
// buffer (a StructuredBuffer read through that view gave AMD's GPUs one texel for all).
[[vk::binding(1, 2)]] ByteAddressBuffer T : register(t1, space2);
uint T_at(int i) { return T.Load((uint)i * 4u); }

[[vk::binding(0, 3)]] cbuffer U : register(b0, space3) {
    uint4 u0;       // flags, texture environment colour, fog colour, framebuffer format
    uint4 u1;       // texture width, height, alpha test (func | ref << 8 | mask << 16), fixed source colour
    int4  dith[4];  // the dither matrix, row by row
    uint4 u2;       // MINZ, MAXZ, the target's scale, a move back past the stride (backend.c)
    float4 u3;      // u and v scale: a pack's image over the texture's texels; its levels; anisotropic samples at most
    uint4 u4;       // colour test: function (0 never, 2 equal, 3 not equal), reference, mask
    uint4 u5;       // F_DREAD: blend and logic op, stencil, the bits kept (write mask), fixed destination colour
    uint4 lsz[3];   // levels 1 on: width | height << 16 (level 0 is u1's)
    uint4 u6;       // slope mode: TEXLODSLOPE's bits, TEXLEVEL's bias, the levels, min | mag << 1 | mip linear << 2
};

#define F_CLEAR     (1u << 0)
#define F_TEX       (1u << 1)
#define F_TFUNC     2           // 3 bits
#define F_TALPHA    (1u << 5)
#define F_TDOUBLE   (1u << 6)
#define F_CLAMPU    (1u << 7)
#define F_CLAMPV    (1u << 8)
#define F_ATEST     (1u << 9)
#define F_FOG       (1u << 10)
#define F_DITHER    (1u << 11)
#define F_ZRANGE    (1u << 12)
#define F_PREMUL    (1u << 13)
#define F_SRC       14          // 4 bits: the source blend factor applied here
#define F_QUANT     (1u << 18)
#define F_DNEG      (1u << 19)   // dither subtracted: the source term of a reverse subtract
#define F_REST      (1u << 20)   // the second pass: how far the dithered source term went below 0
#define F_COPY      (1u << 21)   // guest VRAM drawn over the target as it is, alpha included
#define F_NEAREST   (1u << 22)   // a texture pack's [filtering] says nearest...
#define F_LINEAR    (1u << 23)   // ...or linear
#define F_VIDEO     (1u << 24)   // a video frame drawn larger than the PSP's: Catmull-Rom
#define F_CTEST     (1u << 25)   // the colour test
#define F_MIPS      (1u << 26)   // the game's mip levels, chosen per primitive as the software does
#define F_ADOUBLE   (1u << 27)   // alpha out doubled, for a blend factor 2 * As or 1 - 2 * As
#define F_DREAD     (1u << 28)   // the rest of the software's fragment() here, reading the target
#define F_SFAIL     (1u << 29)   // F_DREAD's pass for pixels the stencil test fails...
#define F_SZFAIL    (1u << 30)   // ...and for those it passes and depth fails (the compare negated)
#define F_STEST     (1u << 31)   // the stencil test; without F_DREAD, one whose result is a constant

int4 unpack(uint c) { return int4(c & 255u, (c >> 8) & 255u, (c >> 16) & 255u, c >> 24); }
int mul8(int a, int b) { return (a * b + 127) / 255; }

// A level of the texels: lw x lh, from `off` on (the levels follow level 0).
struct level { int w, h, off; };

uint level_size(int l) { return l ? lsz[(l - 1) >> 2][(l - 1) & 3] : u1.x | u1.y << 16; }

level level_of(int l) {
    level v;
    v.off = 0;
    for (int i = 0; i < l; i++) v.off += (int)(level_size(i) & 0xFFFFu) * (int)(level_size(i) >> 16);
    v.w = (int)(level_size(l) & 0xFFFFu);
    v.h = (int)(level_size(l) >> 16);
    return v;
}

// Slope mode's choice for a pixel at w, as the software's psp_tex_select: the
// filter (bit 0), the level (bits 1-3) and the 1/16 toward the next (bits 4-7).
uint slope_sel(float w) {
    // log2 in 1/16 steps from the float's bits, TEXLEVEL's bias added
    int detail = (int)((asuint(2.0 * w * asfloat(u6.x)) >> 19) & 0xFFFu) - 127 * 16 + asint(u6.y);
    int levels = (int)u6.z, l = 0, f = 0;
    bool miplin = (u6.w & 4u) != 0;
    if (detail > 0 && levels > 0) {
        int level16 = min(detail, levels * 16);
        if (!miplin) level16 += 8;      // rounds up at x.5
        l = min(level16 >> 4, levels);
        f = miplin ? level16 & 15 : 0;
    }
    uint lin = detail > 0 ? (u6.w & 1u) : ((u6.w >> 1) & 1u);
    return lin | (uint)l << 1 | (uint)f << 4;
}

int4 texel_in(level lv, int x, int y) {
    x = (u0.x & F_CLAMPU) ? clamp(x, 0, lv.w - 1) : ((x % lv.w) + lv.w) % lv.w;     // a pack's image needn't be a power of two
    y = (u0.x & F_CLAMPV) ? clamp(y, 0, lv.h - 1) : ((y % lv.h) + lv.h) % lv.h;
    return unpack(T_at(lv.off + y * lv.w + x));
}

int4 texel(int x, int y) { return texel_in(level_of(0), x, y); }

// Four texels around (u, v) - 0.5, weighted in 1/16 steps.
int4 bilinear_in(level lv, float2 uv) {
    float2 f = uv - 0.5;
    float2 b = floor(f);
    int x = (int)b.x, y = (int)b.y;
    int wx = (int)((f.x - b.x) * 16.0), wy = (int)((f.y - b.y) * 16.0);
    int4 t00 = texel_in(lv, x, y);
    if (wx == 0 && wy == 0) return t00;
    int4 top = t00 * (16 - wx) + texel_in(lv, x + 1, y) * wx;
    int4 bot = texel_in(lv, x, y + 1) * (16 - wx) + texel_in(lv, x + 1, y + 1) * wx;
    return (top * (16 - wy) + bot * wy) >> 8;
}

// Catmull-Rom weights for the four texels around t (0..1 past the second).
float4 catmull_rom(float t) {
    float t2 = t * t, t3 = t2 * t;
    return float4(-0.5 * t3 + t2 - 0.5 * t, 1.5 * t3 - 2.5 * t2 + 1.0, -1.5 * t3 + 2.0 * t2 + 0.5 * t, 0.5 * t3 - 0.5 * t2);
}

// Sixteen texels around (u, v) - 0.5, Catmull-Rom: sharper than bilinear
// where a video's texels are stretched over several pixels.
int4 bicubic(float2 uv) {
    float2 f = uv - 0.5, b = floor(f);
    float4 wx = catmull_rom(f.x - b.x), wy = catmull_rom(f.y - b.y);
    level lv = level_of(0);
    float4 acc = 0;
    for (int j = 0; j < 4; j++) {
        float4 row = 0;
        for (int k = 0; k < 4; k++) row += float4(texel_in(lv, (int)b.x - 1 + k, (int)b.y - 1 + j)) * wx[k];
        acc += row * wy[j];
    }
    return clamp(int4(round(acc)), 0, 255);
}

// Level l of the texture at level 0's (u, v).
int4 sample_level(int l, float2 uv, bool lin) {
    level lv = level_of(l);
    if (l > 0) uv = uv * float2(lv.w, lv.h) / u1.xy;     // u * lw / w, as the software
    return lin ? bilinear_in(lv, uv) : texel_in(lv, (int)floor(uv.x), (int)floor(uv.y));
}

// The texture at (u, v): the game's levels as the software picks them (sel), but no coarser
// than `cap` (anisotropic filtering's), a pack's by lod, or level 0.
int4 tex_at(float2 uv, uint sel, bool lin, float lod, float cap) {
    if (u0.x & F_MIPS) {        // the software's tex_sample: a level, or two by 1/16 steps
        int l = (int)((sel >> 1) & 7u), f = (int)(sel >> 4);
        if (cap < l + f / 16.0) { l = (int)floor(cap); f = (u6.w & 4u) ? (int)((cap - l) * 16.0) : 0; }
        int4 t = sample_level(l, uv, lin);
        if (f > 0) t = (t * (16 - f) + sample_level(l + 1, uv, lin) * f) >> 4;
        return t;
    }
    if (u3.z > 1.0) {
        int l0 = (int)floor(lod), l1 = min(l0 + 1, (int)u3.z - 1), f = (int)((lod - l0) * 16.0);
        int4 t = sample_level(l0, uv, lin);
        if (f > 0) t = (t * (16 - f) + sample_level(l1, uv, lin) * f) >> 4;
        return t;
    }
    return sample_level(0, uv, lin);
}

int4 combine(int4 t, int4 c) {
    uint fl = u0.x;
    bool ta = (fl & F_TALPHA) != 0;
    int4 o;
    uint fn = (fl >> F_TFUNC) & 7u;
    if (fn == 0u) {             // modulate
        o.rgb = (t.rgb * c.rgb + 127) / 255;
        o.a = ta ? mul8(t.a, c.a) : c.a;
    } else if (fn == 1u) {      // decal
        o.rgb = ta ? (t.rgb * t.a + c.rgb * (255 - t.a) + 127) / 255 : t.rgb;
        o.a = c.a;
    } else if (fn == 2u) {      // blend towards the environment colour
        int3 e = unpack(u0.y).rgb;
        o.rgb = (c.rgb * (255 - t.rgb) + e * t.rgb + 127) / 255;
        o.a = ta ? mul8(t.a, c.a) : c.a;
    } else if (fn == 3u) {      // replace
        o.rgb = t.rgb;
        o.a = ta ? t.a : c.a;
    } else {                    // add
        o.rgb = t.rgb + c.rgb;
        o.a = ta ? mul8(t.a, c.a) : c.a;
    }
    if (fl & F_TDOUBLE) o.rgb *= 2;
    return clamp(o, 0, 255);
}

bool alpha_pass(int a) {
    uint at = u1.z;
    int mask = (int)((at >> 16) & 255u), ref = (int)((at >> 8) & 255u) & mask;
    a &= mask;
    uint fn = at & 7u;
    if (fn == 0u) return false;
    if (fn == 1u) return true;
    if (fn == 2u) return a == ref;
    if (fn == 3u) return a != ref;
    if (fn == 4u) return a < ref;
    if (fn == 5u) return a <= ref;
    if (fn == 6u) return a > ref;
    return a >= ref;
}

// A source factor that needs nothing from the destination.
int src_factor(uint code, int ch, int a) {
    if (code == 2u) return a;
    if (code == 3u) return 255 - a;
    if (code == 6u) return min(2 * a, 255);
    if (code == 7u) return max(255 - 2 * a, 0);
    return unpack(u1.w)[ch];    // 10: SFIX
}

// What a 16-bit framebuffer keeps of a colour, read back as 8 bits.
int4 quantize(int4 c, uint fmt) {
    if (fmt == 0u) {
        int3 q = int3(c.r >> 3, c.g >> 2, c.b >> 3);
        return int4((q.r << 3) | (q.r >> 2), (q.g << 2) | (q.g >> 4), (q.b << 3) | (q.b >> 2), 255);
    }
    if (fmt == 1u) {
        int3 q = c.rgb >> 3;
        return int4((q << 3) | (q >> 2), (c.a >> 7) * 255);
    }
    if (fmt == 2u) {
        int4 q = c >> 4;
        return (q << 4) | q;
    }
    return c;
}

// The stencil test, the reference on the left (u5.y: function, operations, reference, mask).
bool stencil_pass(int s) {
    uint st = u5.y, fn = st & 7u;
    int m = (int)(st >> 24), ref = (int)((st >> 16) & 255u) & m;
    s &= m;
    if (fn == 0u) return false;
    if (fn == 2u) return ref == s;
    if (fn == 3u) return ref != s;
    if (fn == 4u) return ref < s;
    if (fn == 5u) return ref <= s;
    if (fn == 6u) return ref > s;
    if (fn == 7u) return ref >= s;
    return true;
}

// A stencil operation on s, per framebuffer format: 4444 steps by 16, 5551 has 0 and 255.
int stencil_op(uint op, int s) {
    int ref = (int)((u5.y >> 16) & 255u);
    uint fmt = u0.w;
    if (op == 1u) return 0;
    if (op == 2u) return ref;
    if (op == 3u) return ~s & 255;
    if (op == 4u) return fmt == 3u ? min(s + 1, 255) : fmt == 2u ? (s < 0xF0 ? s + 0x10 : s) : fmt == 1u ? 255 : s;
    if (op == 5u) return fmt == 3u ? max(s - 1, 0) : fmt == 2u ? (s >= 0x10 ? s - 0x10 : s) : fmt == 1u ? 0 : s;
    return s;
}

// A blend factor for channel ch: codes 0 and 1 name the other colour.
int factor(uint code, bool src, int ch, int4 s, int4 d) {
    int other = src ? d[ch] : s[ch];
    if (code == 0u) return other;
    if (code == 1u) return 255 - other;
    if (code == 2u) return s.a;
    if (code == 3u) return 255 - s.a;
    if (code == 4u) return d.a;
    if (code == 5u) return 255 - d.a;
    if (code == 6u) return min(2 * s.a, 255);
    if (code == 7u) return max(255 - 2 * s.a, 0);
    if (code == 8u) return min(2 * d.a, 255);
    if (code == 9u) return max(255 - 2 * d.a, 0);
    return unpack(src ? u1.w : u5.w)[ch];
}

uint logic_op(uint op, uint o, uint n) {
    if (op == 0u) return 0u;
    if (op == 1u) return n & o;
    if (op == 2u) return n & ~o;
    if (op == 4u) return ~n & o;
    if (op == 5u) return o;
    if (op == 6u) return n ^ o;
    if (op == 7u) return n | o;
    if (op == 8u) return ~(n | o);
    if (op == 9u) return ~(n ^ o);
    if (op == 10u) return ~o;
    if (op == 11u) return n | ~o;
    if (op == 12u) return ~n;
    if (op == 13u) return ~n | o;
    if (op == 14u) return ~(n & o);
    if (op == 15u) return 0xFFFFFFu;
    return n;
}

// c written over raw, the target's pixel, keeping the bits `keep` has set, each
// channel cut to the framebuffer's bits as the software packs it, and read back.
float4 store(int4 c, int4 raw, uint keep) {
    uint fmt = u0.w;
    int4 b = fmt == 0u ? int4(5, 6, 5, 0) : fmt == 1u ? int4(5, 5, 5, 1) : fmt == 2u ? int4(4, 4, 4, 4) : int4(8, 8, 8, 8);
    if (!(u0.x & F_QUANT)) b = int4(8, 8, 8, fmt == 0u ? 0 : 8);  // full colour keeps 8 bits
    int4 o;
    for (int ch = 0; ch < 4; ch++) {
        int n = b[ch], sh = 8 - n;
        int m = (int)((keep >> (8 * ch)) & 255u) >> sh;
        int q = ((clamp(c[ch], 0, 255) >> sh) & ~m) | ((raw[ch] >> sh) & m);
        o[ch] = n == 0 ? raw[ch] : n == 1 ? q * 255 : n == 4 ? q * 17 : n == 8 ? q : (q << sh) | (q >> (n - sh));
    }
    return float4(o) / 255.0;
}

// The software's fragment() from its depth and stencil tests on: c the colour
// after its own tests (or a clear's), dth the dither. One pass draws the pixels
// the stencil test passes (depth as the pipeline tests it); F_SFAIL and F_SZFAIL
// passes before it write what the other pixels get, the stencil op alone.
float4 dread(float4 pos, int4 c, int dth) {
    uint fl = u0.x, keep = u5.z;
    int4 raw = int4(round(D.Load(int3(int2(pos.xy), 0)) * 255.0));
    int4 dst = raw;
    if (u0.w == 0u) dst.a = 0;              // 565 has no alpha: read as 0
    if (fl & F_CLEAR) return store(int4(clamp(c.rgb + dth, 0, 255), c.a), raw, keep);
    int sten = dst.a;
    if (fl & F_STEST) {
        bool pass = stencil_pass(sten);
        if (fl & (F_SFAIL | F_SZFAIL)) {
            if ((fl & F_SFAIL) ? pass : !pass) discard;
            uint op = (u5.y >> ((fl & F_SFAIL) ? 3u : 6u)) & 7u;
            return store(int4(dst.rgb, stencil_op(op, sten)), raw, keep | 0xFFFFFFu);
        }
        if (!pass) discard;
        sten = stencil_op((u5.y >> 9) & 7u, sten);
    }
    uint bl = u5.x;
    if (bl & (1u << 11)) {
        uint op = (bl >> 8) & 7u;
        int3 o;
        for (int ch = 0; ch < 3; ch++) {
            int sc = c[ch], dc = dst[ch];
            int sv = mul8(sc, factor(bl & 15u, true, ch, c, dst)), dv = mul8(dc, factor((bl >> 4) & 15u, false, ch, c, dst));
            o[ch] = op == 0u ? sv + dv : op == 1u ? sv - dv : op == 2u ? dv - sv
                  : op == 3u ? min(sc, dc) : op == 4u ? max(sc, dc) : abs(sc - dc);
        }
        c.rgb = o;
    }
    c.rgb = clamp(c.rgb + dth, 0, 255);
    c.a = sten;
    if (bl & (1u << 16)) {
        uint n = (uint)c.r | (uint)c.g << 8 | (uint)c.b << 16, od = (uint)dst.r | (uint)dst.g << 8 | (uint)dst.b << 16;
        uint r = logic_op((bl >> 12) & 15u, od, n);
        c.rgb = int3(r & 255u, (r >> 8) & 255u, (r >> 16) & 255u);
    }
    return store(c, raw, keep);
}

static bool g_exact_uv = false;     // u and v as the software's to the bit: no snapping
static bool g_drop = false;         // outside a BPR_EX_COVER box's triangle: discarded once the derivatives are taken

// Interpolation lands a hair either side of a 1/16 texel step the software hits exactly
// (1:1 sprites and UI); that close, take the step.
float2 snap16(float2 uv) {
    const float2 g = round(uv * 16.0) / 16.0;
    if (!g_exact_uv && abs(uv.x - g.x) < 1.0 / 1024.0) uv.x = g.x;
    if (!g_exact_uv && abs(uv.y - g.y) < 1.0 / 1024.0) uv.y = g.y;
    return uv;
}

// The texture at (u, v), du and dv its steps across and down the pixel. Anisotropic
// (bpr_backend_anisotropy): where a pixel covers a long thin run of texels, up to u3.w samples
// along it (one a texel at most), and the level from the run's short side, or its length over
// u3.w if that is longer: a pack's level, and a cap on the game's.
int4 tex_filtered(float2 uv, uint sel, bool lin, float lod, float2 du, float2 dv) {
    if (!(lin && u3.w > 1.0)) return tex_at(uv, sel, lin, lod, 16.0);
    const float la = length(du), lb = length(dv), lmax = max(la, lb), lmin = min(la, lb);
    // A helper lane's derivatives can be infinite or NaN: no samples along them, a finite level.
    const bool valid = !isnan(la) && !isnan(lb), finite = valid && !isinf(lmax) && lmax < 65536.0;   // isnan survives fast math
    const float lodn = finite ? clamp(log2(max(max(lmin, lmax / u3.w), 1e-6)), 0.0, u3.z - 1.0)
                              : (valid ? u3.z - 1.0 : 0.0);
    const int n = finite && lmax > 1.0 ? (int)min(ceil(lmax / max(lmin, 1.0)), u3.w) : 1;
    if (n <= 1) return tex_at(uv, sel, lin, lodn, valid ? lodn : 16.0);   // NaN: the game's own level
    const float2 run = la >= lb ? du : dv;
    int4 acc = 0;
    for (int k = 0; k < n; k++) acc += tex_at(uv + run * ((k + 0.5) / n - 0.5), sel, lin, lodn, lodn);
    return (acc + n / 2) / n;
}

// Where a pixel of a 2D triangle (BPR_EX_FLAT) or a sprite drawn larger than the PSP's lies
// nearer the primitive's edges than the PSP's outermost samples, the place it takes the
// texture from instead, in the target's pixels (shade): those samples', or half a texel
// inside the edge if that is nearer, as no nearer sample reaches past it. du, dv: the texture
// as sampled (a pack's included), in level-0 texels; coarse: level-0 texels in a texel of
// the coarsest level sampled; spread: anisotropic filtering's samples reach half a target
// pixel further along the pixel. The PSP samples a triangle's pixel 7/16 into it, its
// left and top edges in, and a sprite's at the centre, both corners in; without MSAA the
// GPU's triangles lie a sixteenth right and down (prims.c). A primitive the PSP draws no
// column or row of stays as it is.
float2 edge_place(VSOut i, float s, float2 du, float2 dv, float2 coarse, bool spread, bool msaa) {
    const bool spr = (i.e1.w & 16u) != 0u;
    const int2 a = asint(i.e0.xy), b = asint(i.e0.zw), c = spr ? a : asint(i.e1.xy);
    const int2 lo = min(a, min(b, c)), hi = max(a, max(b, c));
    const int2 n0 = spr ? (lo + 7) >> 4 : (lo + 8) >> 4;            // the first pixel the PSP draws...
    const int2 n1 = spr ? (hi - 8) >> 4 : ((hi + 8) >> 4) - 1;      // ...and the last
    const float k = spr ? 8.0 : 7.0, sh = spr || msaa ? 0.0 : 1.0;  // in 16ths of a PSP pixel
    const float2 cu = abs(du) / coarse, cv = abs(dv) / coarse;      // in texels of that level, u and v
    const float2 run = float2(max(cu.x, cu.y), max(cv.x, cv.y)) * s;    // its texels a PSP pixel, across and down
    const float2 half_texel = 8.0 / max(run, 1e-6) + (spread ? 8.0 / s : 0.0);
    const float2 l = min(float2(n0 * 16) + k, float2(lo) + half_texel), h = max(float2(n1 * 16) + k, float2(hi) - half_texel);
    const float2 p = i.pos.xy, c0 = (l + sh) / 16.0 * s, c1 = (h + sh) / 16.0 * s;
    return float2(n1.x >= n0.x ? clamp(p.x, c0.x, c1.x) : p.x, n1.y >= n0.y ? clamp(p.y, c0.y, c1.y) : p.y);
}

// Edge function p->q at (x, y), 12.4, in 32-bit wrapping arithmetic: right whenever the result
// fits, which bpr_exact's area makes so for pixels inside.
int edge_fn(int2 p, int2 q, int x, int y) {
    return asint((uint)(q.x - p.x) * (uint)(y - p.y) - (uint)(q.y - p.y) * (uint)(x - p.x));
}

// a * b in 64 bits, two's complement (lo, hi): |a| and |b| up to 2^31 - 1, in 16-bit halves.
uint2 mul_wide(int a, int b) {
    const uint ua = (uint)abs(a), ub = (uint)abs(b);
    const uint a0 = ua & 0xFFFFu, a1 = ua >> 16, b0 = ub & 0xFFFFu, b1 = ub >> 16;
    const uint p01 = a0 * b1, mid = p01 + a1 * b0, p00 = a0 * b0;
    const uint lo = p00 + (mid << 16);
    uint2 r = uint2(lo, a1 * b1 + (mid >> 16) + (mid < p01 ? 0x10000u : 0u) + (lo < p00 ? 1u : 0u));
    if ((a < 0) != (b < 0)) r = uint2(~r.x + 1u, ~r.y + (r.x == 0u ? 1u : 0u));
    return r;
}

// A 64-bit integer (lo, hi) as the nearest float, ties to even, as C converts the software's.
float wide_float(uint2 v) {
    const bool neg = (v.y >> 31) != 0u;
    if (neg) v = uint2(~v.x + 1u, ~v.y + (v.x == 0u ? 1u : 0u));
    if (v.y == 0u && v.x < 0x1000000u) return neg ? -(float)v.x : (float)v.x;
    const int sh = (v.y != 0u ? 32 + (int)firstbithigh(v.y) : (int)firstbithigh(v.x)) - 23;   // 1..40 bits dropped
    uint m, rlo, rhi, hlo, hhi;
    if (sh < 32) { m = (v.x >> sh) | (v.y << (32 - sh)); rlo = v.x & ((1u << sh) - 1u); rhi = 0u; }
    else { m = v.y >> (sh - 32); rlo = v.x; rhi = v.y & ((1u << (sh - 32)) - 1u); }
    if (sh <= 32) { hlo = 1u << (sh - 1); hhi = 0u; } else { hlo = 0u; hhi = 1u << (sh - 33); }
    const bool gt = rhi > hhi || (rhi == hhi && rlo > hlo), eq = rhi == hhi && rlo == hlo;
    int e = sh;
    if (gt || (eq && (m & 1u))) m++;
    if (m == 0x1000000u) { m >>= 1; e++; }
    const float f = asfloat((uint)(127 + 23 + e) << 23 | (m & 0x7FFFFFu));
    return neg ? -f : f;
}

// edge_fn for a triangle whose edge functions pass 32 bits (BPR_EX_WIDE), as a float.
float edge_wide(int2 p, int2 q, int x, int y) {
    const uint2 l = mul_wide(q.x - p.x, y - p.y), r = mul_wide(q.y - p.y, x - p.x);
    return wide_float(uint2(l.x - r.x, l.y - r.y - (l.x < r.x ? 1u : 0u)));
}

// a * b - p exactly, p being a * b rounded (Dekker's product, Veltkamp's split).
float prod_err(float a, float b, float p) {
    precise float ca = 4097.0 * a, cb = 4097.0 * b;
    precise float ah = ca - (ca - a), bh = cb - (cb - b);
    precise float al = a - ah, bl = b - bh;
    precise float e = ((ah * bh - p) + ah * bl + al * bh) + al * bl;
    return e;
}

// n / d rounded to nearest, as the CPU divides (the GPU's division is only within 2.5 ulp):
// of the GPU's quotient and its neighbours, the one that leaves the least remainder.
float div_rn(float n, float d) {
    const float q = n / d;
    if (q == 0.0 || isinf(q) || isnan(q)) return q;
    float best = q, least = asfloat(0x7F800000u);
    for (int k = -2; k <= 2; k++) {
        const float c = asfloat(asint(q) + k);
        precise float p = c * d;
        precise float r = abs((n - p) - prod_err(c, d, p));
        if (r < least) { least = r; best = c; }
    }
    return best;
}

// The software's attributes for this pixel of a triangle (sw_tri), from its barycentrics as it
// takes them, or a sprite's u and v (DrawRectangle): drawn at the PSP's size without MSAA
// (u6.w bit 3), in place of the GPU's.
VSOut exact(VSOut i) {
    if (!(u6.w & 8u)) return i;
    if (i.e1.w & 16u) {
        const int2 p = int2(i.pos.xy), a = asint(i.e0.xy);
        precise float2 t = float2(p * 16 + 8 - a) / 16.0;
        precise float2 uv = float2(i.e5.y, i.e6.y) * t;
        uv = float2(i.e5.x, i.e6.x) + uv;   // into the precise variable: no fused multiply-add
        i.uv = uv;
        g_exact_uv = true;
        return i;
    }
    if (!(i.e1.w & 1u)) return i;
    const int2 a = asint(i.e0.xy), b = asint(i.e0.zw), c = asint(i.e1.xy);
    const int2 p = int2(i.pos.xy);
    const int sx = p.x * 16 + 7, sy = p.y * 16 + 7;
    const float inv = asfloat(i.e1.z);
    const int ea = edge_fn(b, c, sx, sy), eb = edge_fn(c, a, sx, sy), ec = edge_fn(a, b, sx, sy);
    if (i.e1.w & 32u) {         // drawn as its box (BPR_EX_COVER): the software's edge tests
        const uint x = i.e1.w >> 6;
        if (ea < 0 || eb < 0 || ec < 0 || (ec == 0 && (x & 1u)) || (ea == 0 && (x & 2u)) || (eb == 0 && (x & 4u)))
            g_drop = true;
    }
    const bool wide = (i.e1.w & 512u) != 0u;     // BPR_EX_WIDE
    precise float la = (wide ? edge_wide(b, c, sx, sy) : (float)ea) * inv;
    precise float lb = (wide ? edge_wide(c, a, sx, sy) : (float)eb) * inv;
    precise float lc = (wide ? edge_wide(a, b, sx, sy) : (float)ec) * inv;
    if (i.e1.w & 2u) {
        const int4 ca = unpack(i.e2.x), cb = unpack(i.e2.y), cc = unpack(i.e2.z);
        precise float4 s = (float4)ca * la + (float4)cb * lb;
        s = s + (float4)cc * lc;
        s = s + 0.5;
        i.col = (float4)clamp((int4)s, 0, 255);
    }
    precise float zf = i.e3.x * la + i.e3.y * lb;
    zf = zf + i.e3.z * lc;
    precise float zr = zf + 0.5;
    i.z = zf < 0.0 ? 0.0 : (zf > 65535.0 ? 65535.0 : (float)(int)zr);
    precise float fog = i.e4.x * la + i.e4.y * lb;
    fog = fog + i.e4.z * lc;            // into the precise variable: no fused multiply-add
    i.fog = fog;
    precise float2 num = float2(i.e5.x, i.e6.x) * la + float2(i.e5.y, i.e6.y) * lb;
    num = num + float2(i.e5.z, i.e6.z) * lc;
    const float qa = asfloat(i.e2.w), qb = i.e6.w, qc = i.e7.w;     // texture projection
    if (i.e1.w & 4u) {          // perspective: over w, as the GPU does, but the software's sums
        precise float pa = la * i.e7.x, pb = lb * i.e7.y, pc = lc * i.e7.z;
        precise float q = pa + pb;
        q = q + pc;
        precise float d = qa * pa + qb * pb;
        d = (i.e1.w & 8u) ? d + qc * pc : q;
        precise float2 n = float2(i.e5.x, i.e6.x) * pa + float2(i.e5.y, i.e6.y) * pb;
        n = n + float2(i.e5.z, i.e6.z) * pc;
        i.uv = float2(div_rn(n.x, d), div_rn(n.y, d));
        g_exact_uv = true;
        precise float w = i.e3.w * la + i.e4.w * lb;
        w = w + i.e5.w * lc;
        i.sw = w;
    } else if (i.e1.w & 8u) {
        precise float d = qa * la + qb * lb;
        d = d + qc * lc;
        i.uv = float2(div_rn(num.x, d), div_rn(num.y, d));
        g_exact_uv = true;
    } else {
        i.uv = num;
        g_exact_uv = true;
    }
    return i;
}

// The depth the software tests and writes: the interpolated z rounded. The
// GPU's own interpolation is coarser (a tenth of a unit off), which turned
// strict tests between near-equal depths, as where surfaces meet, the other way.
float zround(float z) { return clamp(floor(z + 0.5), 0.0, 65535.0); }

float4 shade(VSOut i, bool msaa) {
    uint fl = u0.x;
    // Projected with a q at or below 0 (prims.c): u and v over q here, per pixel.
    if (((uint)i.lin & 512u) && !g_exact_uv) i.uv /= i.pq;
    // A pack's level from how fast (u, v) runs across the pixel, taken here,
    // before anything can discard; trilinear, as PPSSPP draws a pack's levels.
    float2 du = ddx(i.uv * u3.xy), dv = ddy(i.uv * u3.xy);
    float lod = clamp(0.5 * log2(max(max(dot(du, du), dot(dv, dv)), 1e-12)), 0.0, u3.z - 1.0);
    if (g_drop) discard;
    if (fl & F_COPY) return float4(texel((int)floor(i.uv.x), (int)floor(i.uv.y))) / 255.0;
    // PSP pixels; a primitive drawn past its stride, moved back a stride and down a row for
    // each, at its place before the move (u2.w: the columns, and the rows << 16).
    int2 pix = int2(i.pos.xy) / max((int)u2.z, 1) + int2((int)(u2.w & 0xFFFFu), -(int)(u2.w >> 16));
    if (fl & F_ZRANGE) {
        int z = (int)zround(i.z);
        if (z < (int)u2.x || z > (int)u2.y) discard;
    }
    int4 c = clamp(int4(floor(i.col + 0.5)), 0, 255);
    int d = (fl & F_DITHER) ? dith[pix.y & 3][pix.x & 3] : 0;
    if (fl & F_DNEG) d = -d;
    if (!(fl & F_CLEAR)) {
        if (fl & F_TEX) {
            const float2 uv = snap16(i.uv * u3.xy);
            int4 t;
            uint sel = (uint)i.lin & 511u;
            if (sel & 256u) sel = slope_sel(i.sw);      // slope mode on a triangle whose w varies
            const bool lin = (fl & F_LINEAR) != 0 || ((fl & F_NEAREST) == 0 && (sel & 1u) != 0);
            if (fl & F_VIDEO) {
                t = bicubic(uv);
            } else {
                t = tex_filtered(uv, sel, lin, lod, du, dv);
                // Nearer a 2D primitive's edge than the PSP's outermost pixel centres, the texture
                // as at that centre where it is more transparent there: at 8x a sprite's edge took
                // half of the texel beyond its rectangle on the sheet and the PSP's an eighth (a
                // line along it), while opaque tiles and strips still meet as they are drawn.
                if ((i.e1.w & (16u | 1024u)) && u2.z > 1u && (fl & F_TALPHA) && t.a > 0) {
                    int lc = 0;     // the coarsest level tex_at takes: the next one too where it blends
                    if (fl & F_MIPS) lc = min((int)((sel >> 1) & 7u) + ((sel >> 4) > 0u ? 1 : 0), (int)u6.z);
                    else if (u3.z > 1.0) lc = min((int)floor(lod) + (lod > floor(lod) ? 1 : 0), (int)u3.z - 1);
                    const level lv = level_of(lc);
                    const float2 coarse = float2(u1.xy) / max(float2(lv.w, lv.h), 1.0);
                    const float2 e = edge_place(i, (float)u2.z, du, dv, coarse, lin && u3.w > 1.0, msaa) - i.pos.xy;
                    if (any(e != 0.0)) {
                        const int4 tc = tex_filtered(snap16(i.uv * u3.xy + du * e.x + dv * e.y), sel, lin, lod, du, dv);
                        if (tc.a < t.a) t = tc;
                    }
                }
            }
            c = combine(t, c);
        }
        if ((fl & F_ATEST) && !alpha_pass(c.a)) discard;
        if (fl & F_FOG) {
            int f = i.fog >= 1.0 ? 255 : (i.fog > 0.0 ? (int)(i.fog * 256.0) : 0);
            int3 fc = unpack(u0.z).rgb;
            c.rgb = (c.rgb * f + fc * (255 - f) + 255) / 256;
        }
        if (fl & F_CTEST) {
            uint rgb = (uint)c.r | (uint)c.g << 8 | (uint)c.b << 16, m = u4.z;
            bool eq = (rgb & m) == (u4.y & m);
            if (u4.x == 0u || (u4.x == 2u && !eq) || (u4.x == 3u && eq)) discard;
        }
        if (fl & F_PREMUL) {
            uint code = (fl >> F_SRC) & 15u;
            c.r = mul8(c.r, src_factor(code, 0, c.a));
            c.g = mul8(c.g, src_factor(code, 1, c.a));
            c.b = mul8(c.b, src_factor(code, 2, c.a));
        }
    }
    if (fl & F_DREAD) return dread(i.pos, c, d);
    if (fl & F_STEST) c.a = stencil_op((u5.y >> 9) & 7u, 0);   // a fixed stencil (backend.c's stencil_fixed): zero or the reference
    c.rgb = clamp((fl & F_REST) ? -(c.rgb + d) : c.rgb + d, 0, 255);
    if (fl & F_QUANT) c = quantize(c, u0.w);
    if (fl & F_ADOUBLE) c.a = min(2 * c.a, 255);   // the target's alpha isn't written: the blend reads it
    return float4(c) / 255.0;
}

float4 ps_main(VSOut i, out float depth : SV_Depth) : SV_Target0 {
    i = exact(i);
    depth = zround(i.z) / 65535.0;
    return shade(i, false);
}

// With MSAA the GPU's own depth, per sample, so surfaces that cross stay smooth; the
// depth as the software's goes to a second target, which is what reads it back.
float4 ps_msaa(VSOut i, out float zc : SV_Target1) : SV_Target0 {
    zc = zround(i.z) / 65535.0;
    return shade(i, true);
}

// The guest's depth buffer over the GPU's, after a primitive the software drew
// (it wrote depth into VRAM only): T holds one 16-bit depth per PSP pixel of a
// u1.x-wide target. Colour is left alone (the pipeline writes no channels).
float4 ps_depth(VSOut i, out float depth : SV_Depth, out float zc : SV_Target1) : SV_Target0 {
    int2 p = int2(floor(i.uv));
    depth = float(T_at(p.y * (int)u1.x + p.x) & 0xFFFFu) / 65535.0;
    zc = depth;                         // with MSAA, the depth as colour too
    return float4(0, 0, 0, 0);
}
