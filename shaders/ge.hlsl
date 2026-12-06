// The GE's per-pixel work, as psprecomp's software rasterizer does it
// (its src/render.c, fragment()): texture function, alpha test, fog, dither and
// the framebuffer format, in the same integer steps, so a GPU frame can be
// compared with a software one pixel for pixel. Depth test and most blending
// are the GPU's fixed function; the depth they test is the software's, rounded
// here, and a source factor that needs no destination is applied here, with the
// software's rounding.
//
// Built by tools/shaders.py into DXIL (Direct3D 12) and SPIR-V (Vulkan).
// Bindings follow SDL's GPU conventions: fragment storage buffers in set /
// space 2, fragment uniforms in set / space 3.

struct VSIn {
    [[vk::location(0)]] float4 pos : TEXCOORD0;   // clip space
    [[vk::location(1)]] float4 col : TEXCOORD1;   // 0..255 per channel
    [[vk::location(2)]] float4 uvf : TEXCOORD2;   // u, v (texels), fog, bilinear
};

struct VSOut {
    float4 pos : SV_Position;
    [[vk::location(0)]] noperspective float4 col : TEXCOORD0;   // the GE doesn't correct colour
    [[vk::location(1)]] float2 uv : TEXCOORD1;                  // ...but does texture coordinates
    [[vk::location(2)]] noperspective float fog : TEXCOORD2;
    [[vk::location(3)]] nointerpolation float lin : TEXCOORD3;  // the software's sampling choice (prims.h)
    [[vk::location(4)]] noperspective float z : TEXCOORD4;      // depth, 0..65535, screen-linear as the software's
};

VSOut vs_main(VSIn i) {
    VSOut o;
    o.pos = i.pos;
    o.col = i.col;
    o.uv = i.uvf.xy;
    o.fog = i.uvf.z;
    o.lin = i.uvf.w;
    o.z = i.pos.z / i.pos.w * 65535.0;
    return o;
}

// Decoded texels, 0xAABBGGRR, tex_w x tex_h.
[[vk::binding(0, 2)]] StructuredBuffer<uint> T : register(t0, space2);

[[vk::binding(0, 3)]] cbuffer U : register(b0, space3) {
    uint4 u0;       // flags, texture environment colour, fog colour, framebuffer format
    uint4 u1;       // texture width, height, alpha test (func | ref << 8 | mask << 16), fixed source colour
    int4  dith[4];  // the dither matrix, row by row
    uint4 u2;       // MINZ, MAXZ, the target's scale
    float4 u3;      // u and v scale: a pack's image over the texture's texels; its levels
    uint4 u4;       // colour test: function (0 never, 2 equal, 3 not equal), reference, mask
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

int4 unpack(uint c) { return int4(c & 255u, (c >> 8) & 255u, (c >> 16) & 255u, c >> 24); }
int mul8(int a, int b) { return (a * b + 127) / 255; }

// A level of the texels: lw x lh, from `off` on (a pack's levels follow level 0).
struct level { int w, h, off; };

level level_of(int l) {
    level v;
    v.w = (int)u1.x;
    v.h = (int)u1.y;
    v.off = 0;
    for (int i = 0; i < l; i++) {
        v.off += v.w * v.h;
        v.w = max(v.w >> 1, 1);
        v.h = max(v.h >> 1, 1);
    }
    return v;
}

int4 texel_in(level lv, int x, int y) {
    x = (u0.x & F_CLAMPU) ? clamp(x, 0, lv.w - 1) : ((x % lv.w) + lv.w) % lv.w;     // a pack's image needn't be a power of two
    y = (u0.x & F_CLAMPV) ? clamp(y, 0, lv.h - 1) : ((y % lv.h) + lv.h) % lv.h;
    return unpack(T[lv.off + y * lv.w + x]);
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

// Level l of a pack's image at level 0's (u, v).
int4 sample_level(int l, float2 uv, bool lin) {
    level lv = level_of(l);
    if (l > 0) uv *= float2(lv.w, lv.h) / u1.xy;
    return lin ? bilinear_in(lv, uv) : texel_in(lv, (int)floor(uv.x), (int)floor(uv.y));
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

// The depth the software tests and writes: the interpolated z rounded. The
// GPU's own interpolation is coarser (a tenth of a unit off), which turned
// strict tests between near-equal depths, as where surfaces meet, the other way.
float zround(float z) { return clamp(floor(z + 0.5), 0.0, 65535.0); }

float4 shade(VSOut i) {
    uint fl = u0.x;
    // A pack's level from how fast (u, v) runs across the pixel, taken here,
    // before anything can discard; trilinear, as PPSSPP draws a pack's levels.
    float2 du = ddx(i.uv * u3.xy), dv = ddy(i.uv * u3.xy);
    float lod = clamp(0.5 * log2(max(max(dot(du, du), dot(dv, dv)), 1e-12)), 0.0, u3.z - 1.0);
    if (fl & F_COPY) return float4(texel((int)floor(i.uv.x), (int)floor(i.uv.y))) / 255.0;
    int2 pix = int2(i.pos.xy) / max((int)u2.z, 1);      // PSP pixels
    if (fl & F_ZRANGE) {
        int z = (int)zround(i.z);
        if (z < (int)u2.x || z > (int)u2.y) discard;
    }
    int4 c = clamp(int4(floor(i.col + 0.5)), 0, 255);
    int d = (fl & F_DITHER) ? dith[pix.y & 3][pix.x & 3] : 0;
    if (fl & F_DNEG) d = -d;
    if (!(fl & F_CLEAR)) {
        if (fl & F_TEX) {
            // Interpolation lands a hair either side of a 1/16 texel step the
            // software hits exactly (1:1 sprites and UI); that close, take the step.
            float2 uv = i.uv * u3.xy, g = round(uv * 16.0) / 16.0;
            if (abs(uv.x - g.x) < 1.0 / 1024.0) uv.x = g.x;
            if (abs(uv.y - g.y) < 1.0 / 1024.0) uv.y = g.y;
            int4 t;
            const uint sel = (uint)i.lin;
            const bool lin = (fl & F_LINEAR) != 0 || ((fl & F_NEAREST) == 0 && (sel & 1u) != 0);
            if (fl & F_VIDEO) {
                t = bicubic(uv);
            } else if (fl & F_MIPS) {   // the software's tex_sample: a level, or two by 1/16 steps
                int l = (int)((sel >> 1) & 7u), f = (int)(sel >> 4);
                t = sample_level(l, uv, lin);
                if (f > 0) t = (t * (16 - f) + sample_level(l + 1, uv, lin) * f) >> 4;
            } else if (u3.z > 1.0) {
                int l0 = (int)floor(lod), l1 = min(l0 + 1, (int)u3.z - 1), f = (int)((lod - l0) * 16.0);
                t = sample_level(l0, uv, lin);
                if (f > 0) t = (t * (16 - f) + sample_level(l1, uv, lin) * f) >> 4;
            } else {
                t = sample_level(0, uv, lin);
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
    c.rgb = clamp((fl & F_REST) ? -(c.rgb + d) : c.rgb + d, 0, 255);
    if (fl & F_QUANT) c = quantize(c, u0.w);
    if (fl & F_ADOUBLE) c.a = min(2 * c.a, 255);   // the target's alpha isn't written: the blend reads it
    return float4(c) / 255.0;
}

float4 ps_main(VSOut i, out float depth : SV_Depth) : SV_Target0 {
    depth = zround(i.z) / 65535.0;
    return shade(i);
}

// With MSAA the GPU's own depth, per sample, so surfaces that cross stay smooth.
float4 ps_msaa(VSOut i) : SV_Target0 { return shade(i); }

// The guest's depth buffer over the GPU's, after a primitive the software drew
// (it wrote depth into VRAM only): T holds one 16-bit depth per PSP pixel of a
// u1.x-wide target. Colour is left alone (the pipeline writes no channels).
float4 ps_depth(VSOut i, out float depth : SV_Depth) : SV_Target0 {
    int2 p = int2(floor(i.uv));
    depth = float(T[p.y * (int)u1.x + p.x] & 0xFFFFu) / 65535.0;
    return float4(0, 0, 0, 0);
}
