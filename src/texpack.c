/* See texpack.h. The rules follow PPSSPP's texture replacer (GPU/Common/
 * TextureReplacer.cpp, TextureCacheCommon) and xxHash's published spec;
 * nothing is copied from either. */

#define _CRT_SECURE_NO_WARNINGS     /* MSVC: sscanf on ini lines this file bounds itself */
#include "texpack.h"
#include "psprecomp/mem.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- hashes -------------------------------------------------------------- */

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static uint32_t rotl32(uint32_t x, int r) { return x << r | x >> (32 - r); }
static uint64_t rotl64(uint64_t x, int r) { return x << r | x >> (64 - r); }

/* PPSSPP's "quick" hash. On 16-byte-aligned data a multiple of 64 bytes
 * long: 64-byte blocks folded into eight 16-bit lanes, viewed in places as
 * four 32-bit ones, the multipliers stepping by 0x2455 a block. Otherwise a
 * running add-and-xor of 32-bit word pairs. */
uint32_t bpr_quick_hash(const void *data, uint32_t size, int aligned) {
    const uint8_t *p = data;
    uint32_t check = 0;
    if (aligned && (size & 0x3F) == 0) {
        uint16_t c[8] = { 0 }, m[8] = { 0xC00B, 0x9BD9, 0x4B73, 0xB651, 0x4D9B, 0x4309, 0x0083, 0x0001 };
        for (uint32_t off = 0; off < size; off += 64, p += 64) {
            for (int j = 0; j < 8; j++) c[j] = (uint16_t)(c[j] + (uint16_t)(rd16(p + 2 * j) * m[j]));
            for (int j = 0; j < 4; j++) {
                uint32_t x = (uint32_t)c[2 * j] | (uint32_t)c[2 * j + 1] << 16;
                x = (x ^ rd32(p + 16 + 4 * j)) + rd32(p + 32 + 4 * j);
                c[2 * j] = (uint16_t)x;
                c[2 * j + 1] = (uint16_t)(x >> 16);
            }
            for (int j = 0; j < 8; j++) c[j] ^= (uint16_t)(rd16(p + 48 + 2 * j) * m[j]);
            for (int j = 0; j < 8; j++) m[j] = (uint16_t)(m[j] + 0x2455);
        }
        for (int j = 0; j < 4; j++)
            check += ((uint32_t)c[2 * j] | (uint32_t)c[2 * j + 1] << 16) + ((uint32_t)m[2 * j] | (uint32_t)m[2 * j + 1] << 16);
    } else {
        for (uint32_t i = 0; i < size / 8; i++, p += 8) {
            check += rd32(p);
            check ^= rd32(p + 4);
        }
    }
    return check;
}

#define P32_1 0x9E3779B1u
#define P32_2 0x85EBCA77u
#define P32_3 0xC2B2AE3Du
#define P32_4 0x27D4EB2Fu
#define P32_5 0x165667B1u

static uint32_t round32(uint32_t acc, uint32_t lane) { return rotl32(acc + lane * P32_2, 13) * P32_1; }

uint32_t bpr_xxh32(const void *data, size_t n, uint32_t seed) {
    const uint8_t *p = data, *end = p + n;
    uint32_t acc;
    if (n >= 16) {
        uint32_t v[4] = { seed + P32_1 + P32_2, seed + P32_2, seed, seed - P32_1 };
        for (; end - p >= 16; p += 16)
            for (int i = 0; i < 4; i++) v[i] = round32(v[i], rd32(p + 4 * i));
        acc = rotl32(v[0], 1) + rotl32(v[1], 7) + rotl32(v[2], 12) + rotl32(v[3], 18);
    } else {
        acc = seed + P32_5;
    }
    acc += (uint32_t)n;
    for (; end - p >= 4; p += 4) acc = rotl32(acc + rd32(p) * P32_3, 17) * P32_4;
    for (; p < end; p++) acc = rotl32(acc + *p * P32_5, 11) * P32_1;
    acc ^= acc >> 15;
    acc *= P32_2;
    acc ^= acc >> 13;
    acc *= P32_3;
    return acc ^ acc >> 16;
}

#define P64_1 0x9E3779B185EBCA87ull
#define P64_2 0xC2B2AE3D27D4EB4Full
#define P64_3 0x165667B19E3779F9ull
#define P64_4 0x85EBCA77C2B2AE63ull
#define P64_5 0x27D4EB2F165667C5ull

static uint64_t round64(uint64_t acc, uint64_t lane) { return rotl64(acc + lane * P64_2, 31) * P64_1; }

uint64_t bpr_xxh64(const void *data, size_t n, uint64_t seed) {
    const uint8_t *p = data, *end = p + n;
    uint64_t acc;
    if (n >= 32) {
        uint64_t v[4] = { seed + P64_1 + P64_2, seed + P64_2, seed, seed - P64_1 };
        for (; end - p >= 32; p += 32)
            for (int i = 0; i < 4; i++) v[i] = round64(v[i], rd64(p + 8 * i));
        acc = rotl64(v[0], 1) + rotl64(v[1], 7) + rotl64(v[2], 12) + rotl64(v[3], 18);
        for (int i = 0; i < 4; i++) acc = (acc ^ round64(0, v[i])) * P64_1 + P64_4;
    } else {
        acc = seed + P64_5;
    }
    acc += (uint64_t)n;
    for (; end - p >= 8; p += 8) acc = rotl64(acc ^ round64(0, rd64(p)), 27) * P64_1 + P64_4;
    if (end - p >= 4) { acc = rotl64(acc ^ (uint64_t)rd32(p) * P64_1, 23) * P64_2 + P64_3; p += 4; }
    for (; p < end; p++) acc = rotl64(acc ^ *p * P64_5, 11) * P64_1;
    acc ^= acc >> 33;
    acc *= P64_2;
    acc ^= acc >> 29;
    acc *= P64_3;
    return acc ^ acc >> 32;
}

/* ---- the pack ------------------------------------------------------------ */

enum { HASH_QUICK, HASH_XXH32, HASH_XXH64 };

typedef struct { uint64_t ck; uint32_t h; char *file; } alias;   /* file "": leave the texture */
typedef struct { uint64_t ck; uint32_t h; int level, seq; char *file; } named;   /* seq: later wins */
typedef struct { uint64_t ck; uint32_t h; int mode; } filt;
typedef struct { uint32_t addr; int w, h, nw, nh; } hrange;
typedef struct { int w, h; float v; } rrange;

static struct {
    int active, hash, ignore_addr, reduce;
    alias *a;
    int na;
    filt *f;
    int nf;
    hrange *r;
    int nr;
    rrange *rr;
    int nrr;
} g;

static char *dup(const char *s) {
    const size_t n = strlen(s) + 1;
    char *d = malloc(n);
    return d ? memcpy(d, s, n) : NULL;
}

static named *g_named;
static int g_nnamed, g_cnamed;

static void add_named(uint64_t ck, uint32_t h, int level, const char *file) {
    if (g_nnamed == g_cnamed) {
        const int c = g_cnamed ? g_cnamed * 2 : 256;
        named *n = realloc(g_named, (size_t)c * sizeof *g_named);
        if (!n) return;
        g_named = n;
        g_cnamed = c;
    }
    char *f = dup(file);
    if (!f) return;
    for (char *c = f; *c; c++)
        if (*c == '\\') *c = '/';
    g_named[g_nnamed] = (named){ ck, h, level, g_nnamed, f };
    g_nnamed++;
}

static int same_nocase(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static int cmp_key(uint64_t ack, uint32_t ah, uint64_t bck, uint32_t bh) {
    return ack != bck ? (ack < bck ? -1 : 1) : ah != bh ? (ah < bh ? -1 : 1) : 0;
}
static int cmp_alias(const void *x, const void *y) {
    const alias *a = x, *b = y;
    return cmp_key(a->ck, a->h, b->ck, b->h);
}

/* By key, then level, then the latest first: the ini, read after the folder, wins. */
static int cmp_named(const void *x, const void *y) {
    const named *a = x, *b = y;
    const int c = cmp_key(a->ck, a->h, b->ck, b->h);
    return c ? c : a->level != b->level ? (a->level < b->level ? -1 : 1) : (a->seq < b->seq) - (a->seq > b->seq);
}

/* PPSSPP's alias map: a key's levels from 0 on; a key with no level 0, or an
 * empty level-0 name, leaves its texture alone. Only level 0 is kept: the
 * GPU path draws no mip levels. Sorted, so g.a comes out sorted too. */
static void build_aliases(void) {
    if (g_nnamed) qsort(g_named, (size_t)g_nnamed, sizeof *g_named, cmp_named);
    g.a = g_nnamed ? malloc((size_t)g_nnamed * sizeof *g.a) : NULL;
    for (int i = 0; g.a && i < g_nnamed; i++) {
        if (g.na && g.a[g.na - 1].ck == g_named[i].ck && g.a[g.na - 1].h == g_named[i].h) continue;
        char *file = dup(g_named[i].level == 0 ? g_named[i].file : "");   /* a key's lowest level comes first */
        if (file) g.a[g.na++] = (alias){ g_named[i].ck, g_named[i].h, file };
    }
    for (int i = 0; i < g_nnamed; i++) free(g_named[i].file);
    free(g_named);
    g_named = NULL;
    g_nnamed = g_cnamed = 0;
}

/* "hash[_level]" as PPSSPP reads it: up to 16 hex digits of cache key, up to
 * 8 of data hash, then an optional level. */
static int parse_hash(const char *s, uint64_t *ck, uint32_t *h, int *level) {
    unsigned long long a = 0;
    unsigned int b = 0;
    int l = 0;
    if (sscanf(s, "%16llx%8x_%d", &a, &b, &l) < 1) return 0;
    *ck = a;
    *h = b;
    if (level) *level = l;
    return 1;
}

/* A hash-named image in the pack's root: 24 hex digits, or 24 plus "_N". */
static void add_root_file(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot || name[0] == '.') return;
    const size_t base = (size_t)(dot - name);
    if (!(base == 24 || ((base == 26 || base == 27) && name[24] == '_'))) return;
    static const char *const EXT[] = { ".png", ".ktx2", ".dds", ".zim" };
    int ok = 0;
    for (int i = 0; i < 4; i++) ok |= same_nocase(dot, EXT[i]);
    if (!ok) return;
    char hash[32];
    memcpy(hash, name, base);
    hash[base] = 0;
    uint64_t ck;
    uint32_t h;
    int level = 0;
    if (parse_hash(hash, &ck, &h, &level)) add_named(ck, h, level, name);
}

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    if (e - s >= 2 && s[0] == '"' && e[-1] == '"') { e[-1] = 0; s++; }    /* ignoreAddress = "true" */
    return s;
}

static int truth(const char *v) { return same_nocase(v, "true") || strcmp(v, "1") == 0; }

/* "0x09936980,512,512 = 480,272": hash only that much of a texture at that
 * address and size. The address may leave out 0x. */
static void parse_hashrange(const char *k, const char *v) {
    unsigned int a, w, h, nw, nh;
    if (sscanf(k, "%x , %u , %u", &a, &w, &h) != 3 || sscanf(v, "%u , %u", &nw, &nh) != 2) return;
    if (nw > w || nh > h || !nw || !nh) return;     /* bigger than the texture, or empty: ignored */
    hrange *r = realloc(g.r, (size_t)(g.nr + 1) * sizeof *g.r);
    if (!r) return;
    g.r = r;
    g.r[g.nr++] = (hrange){ a, (int)w, (int)h, (int)nw, (int)nh };
}

static void parse_reducerange(const char *k, const char *v) {
    unsigned int w, h;
    float f;
    if (sscanf(k, "%u , %u", &w, &h) != 2 || sscanf(v, "%f", &f) != 1 || f == 0.0f) return;
    rrange *rr = realloc(g.rr, (size_t)(g.nrr + 1) * sizeof *g.rr);
    if (!rr) return;
    g.rr = rr;
    g.rr[g.nrr++] = (rrange){ (int)w, (int)h, f };
}

static void parse_filter(const char *k, const char *v) {
    uint64_t ck;
    uint32_t h;
    if (!parse_hash(k, &ck, &h, NULL)) return;
    const int mode = same_nocase(v, "nearest") ? 1 : same_nocase(v, "linear") ? 2 : same_nocase(v, "auto") ? 0 : -1;
    if (mode < 0) return;
    filt *nf = realloc(g.f, (size_t)(g.nf + 1) * sizeof *g.f);
    if (!nf) return;
    g.f = nf;
    g.f[g.nf++] = (filt){ ck, h, mode };
}

/* textures.ini: [options], [hashes], [hashranges], [filtering],
 * [reducehashranges]. A per-game override file ([games]) is not read. */
static int read_ini(FILE *f, const char **error) {
    char line[1024], section[64] = "";
    int have_hash = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strchr(line, '\n') && !feof(f)) {      /* longer than the buffer: skipped whole */
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
            continue;
        }
        char *s = trim(strncmp(line, "\xEF\xBB\xBF", 3) == 0 ? line + 3 : line);    /* a UTF-8 BOM, as Notepad writes */
        if (!*s || *s == ';' || *s == '#') continue;
        if (*s == '[') {
            char *e = strchr(s, ']');
            if (e) *e = 0;
            snprintf(section, sizeof section, "%s", s + 1);
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = trim(s), *v = eq + 1;
        while (isspace((unsigned char)*v)) v++;
        const size_t vn = strlen(v);                /* the line's end, already trimmed */
        if (!(vn >= 2 && v[0] == '"' && v[vn - 1] == '"'))
            v[strcspn(v, "#")] = 0;                 /* PPSSPP's ini: # starts a comment unless the value is quoted */
        v = trim(v);
        if (same_nocase(section, "options")) {
            if (same_nocase(k, "hash")) {
                have_hash = 1;
                if (same_nocase(v, "quick")) g.hash = HASH_QUICK;
                else if (same_nocase(v, "xxh32")) g.hash = HASH_XXH32;
                else if (same_nocase(v, "xxh64")) g.hash = HASH_XXH64;
                else { *error = "textures.ini: unsupported hash type"; return -1; }
            } else if (same_nocase(k, "ignoreAddress")) {
                g.ignore_addr = truth(v);
            } else if (same_nocase(k, "reduceHash")) {
                g.reduce = truth(v);
            }
        } else if (same_nocase(section, "hashes")) {
            uint64_t ck;
            uint32_t h;
            int level = 0;
            if (parse_hash(k, &ck, &h, &level)) add_named(ck, h, level, v);
        } else if (same_nocase(section, "hashranges")) {
            parse_hashrange(k, v);
        } else if (same_nocase(section, "filtering")) {
            parse_filter(k, v);
        } else if (same_nocase(section, "reducehashranges")) {
            parse_reducerange(k, v);
        }
    }
    if (!have_hash) { *error = "textures.ini: hash type not specified"; return -1; }
    if (g.hash == HASH_QUICK) g.ignore_addr = g.reduce = 0;     /* both need a safer hash */
    return 0;
}

void bpr_pack_close(void) {
    for (int i = 0; i < g.na; i++) free(g.a[i].file);
    free(g.a);
    free(g.f);
    free(g.r);
    free(g.rr);
    memset(&g, 0, sizeof g);
}

int bpr_pack_open(const char *dir, const char *const *root, int nroot, const char **error) {
    bpr_pack_close();
    *error = NULL;
    char path[1024];
    snprintf(path, sizeof path, "%s/textures.ini", dir);
    for (int i = 0; i < nroot; i++) add_root_file(root[i]);
    FILE *f = fopen(path, "r");
    if (f) {
        const int r = read_ini(f, error);
        fclose(f);
        if (r) { build_aliases(); bpr_pack_close(); return -1; }
    }
    build_aliases();
    if (!f && !g.na) { *error = "no textures.ini and no hash-named images"; return -1; }
    g.active = 1;
    return 0;
}

int bpr_pack_active(void) { return g.active; }

/* ---- keys ---------------------------------------------------------------- */

static const uint8_t BPP[11] = { 16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8 };

static int lookup_range(uint32_t addr, int w, int h, int *nw, int *nh) {
    for (int i = 0; i < g.nr; i++)
        if (g.r[i].addr == addr && g.r[i].w == w && g.r[i].h == h) { *nw = g.r[i].nw; *nh = g.r[i].nh; return 1; }
    *nw = w;
    *nh = h;
    return 0;
}

static float reduce_for(int w, int h) {
    for (int i = 0; i < g.nrr; i++)
        if (g.rr[i].w == w && g.rr[i].h == h) return g.rr[i].v;
    return 0.5f;
}

static int log2i(int v) { int l = 0; while (v > 1) { v >>= 1; l++; } return l; }

static uint32_t hash_bytes(const uint8_t *p, uint32_t n) {
    switch (g.hash) {
    case HASH_XXH32: return bpr_xxh32(p, n, 0xBACD7814u);
    case HASH_XXH64: return (uint32_t)bpr_xxh64(p, n, 0xBACD7814u);
    default:         return bpr_quick_hash(p, n, ((uintptr_t)p & 0xF) == 0);
    }
}

int bpr_pack_key(const psp_draw_state *st, int max_v, uint64_t *cachekey, uint32_t *hash) {
    const int fmt = st->tex_fmt;
    if (fmt < 0 || fmt > PSP_TPSM_DXT5) return 0;
    const uint32_t addr = st->tex_addr & 0x0FFFFFF0u;     /* as TBP0/TBW0 give it: 16-byte aligned */
    const uint32_t bpp = BPP[fmt];

    /* Cache key: address, then TSIZE's two logs, the palette's hash xored in. */
    uint64_t ck = (uint64_t)(addr & 0x3FFFFFFFu) << 32 | (uint32_t)(log2i(st->tex_w) | log2i(st->tex_h) << 8);
    if (fmt & 4) {
        const int base = ((int)(st->clut_cmode >> 16) & 0x1F) << 4;
        const int bytes = base * ((st->clut_cmode & 3) == 3 ? 4 : 2) + st->clut_load_bytes;
        const int n = bytes < st->clut_max_bytes ? bytes : st->clut_max_bytes;
        const uint32_t ch = st->clut ? bpr_xxh32(st->clut, (size_t)(n > 0 ? n : 0), 0xC0108888u) : 0;
        ck ^= ch ^ (0xC5000000u | (st->clut_cmode & 0xFFFFFFu));
    }
    *cachekey = ck;

    /* Data hash: the texture's bytes, as much of a 512-tall one as the draw
     * reaches in through mode (272 at least), or a [hashranges] part. */
    int w = st->tex_w, h = st->tex_h;
    if (!lookup_range(addr, w, h, &w, &h)) {
        const int seen = max_v > 272 ? max_v : 272;
        if (h == 512 && max_v > 0 && seen < 512) h = seen;
    }
    const float red = g.reduce ? reduce_for(w, h) : 1.0f;
    uint32_t bufw = (uint32_t)st->tex_bw & (fmt >= PSP_TPSM_DXT1 ? 0x7FFu : 0x7FFu & ~(128u / bpp - 1));
    if (!bufw) bufw = 128 / bpp;
    *hash = 0;
    if (bufw <= (uint32_t)w) {          /* rows run on: one span */
        const uint32_t px = bufw * (uint32_t)h + ((uint32_t)w - bufw);
        const uint32_t size = (uint32_t)((float)(bpp * px / 8) * red);
        const uint8_t *p = psp_mem_ptr(addr, size);
        if (p) *hash = hash_bytes(p, size);
        return 1;
    }
    const uint32_t line = (uint32_t)((float)(bpp * (uint32_t)w / 8) * red), stride = bpp * bufw / 8;
    const uint8_t *p = psp_mem_ptr(addr, stride * (uint32_t)(h - 1) + line);
    if (!p) return 1;
    uint32_t r = 0;
    for (int y = 0; y < h; y++, p += stride) r = r * 11 ^ hash_bytes(p, line);
    *hash = r;
    return 1;
}

/* PPSSPP's search order: the exact key, then with parts zeroed (palette
 * only; address and palette; palette and data; address and data; data). */
static const alias *find_alias(uint64_t ck, uint32_t h) {
    const uint64_t lo = ck & 0xFFFFFFFFull, hi = ck & ~0xFFFFFFFFull;
    const struct { uint64_t ck; uint32_t h; int with_addr; } tries[6] = {
        { ck, h, 0 }, { lo, 0, 0 }, { ck, 0, 1 }, { lo, h, 0 }, { hi, h, 1 }, { 0, h, 0 } };
    for (int i = 0; i < 6; i++) {
        if (tries[i].with_addr && g.ignore_addr) continue;
        const alias key = { tries[i].ck, tries[i].h, NULL };
        const alias *a = g.na ? bsearch(&key, g.a, (size_t)g.na, sizeof *g.a, cmp_alias) : NULL;
        if (a) return a;
    }
    return NULL;
}

static int find_filter(uint64_t ck, uint32_t h) {
    const uint64_t lo = ck & 0xFFFFFFFFull, hi = ck & ~0xFFFFFFFFull;
    const struct { uint64_t ck; uint32_t h; int with_addr; } tries[7] = {
        { ck, h, 0 }, { lo, 0, 0 }, { ck, 0, 1 }, { lo, h, 0 }, { hi, h, 1 }, { 0, h, 0 }, { 0, 0, 0 } };
    for (int i = 0; i < 7; i++) {
        if (tries[i].with_addr && g.ignore_addr) continue;
        for (int k = 0; k < g.nf; k++)
            if (g.f[k].ck == tries[i].ck && g.f[k].h == tries[i].h) return g.f[k].mode;
    }
    return 0;
}

const char *bpr_pack_find(uint64_t cachekey, uint32_t hash, int *filter, int *w, int *h) {
    *filter = 0;
    if (!g.active) return NULL;
    lookup_range((uint32_t)(cachekey >> 32), *w, *h, w, h);
    if (g.ignore_addr) cachekey &= 0xFFFFFFFFull;
    const alias *a = find_alias(cachekey, hash);
    if (a && !*a->file) return a->file;         /* left alone: no [filtering] either */
    *filter = find_filter(cachekey, hash);      /* PPSSPP filters a texture with no image too */
    return a ? a->file : NULL;
}

void bpr_pack_name(uint64_t cachekey, uint32_t hash, char out[25]) {
    snprintf(out, 25, "%016llx%08x", (unsigned long long)cachekey, (unsigned)hash);
}
