/* Texture-pack rules: the hashes against vectors from xxHash's reference
 * code and PPSSPP's quick hash, the cache key and data hash a texture gets,
 * and textures.ini's lookups. A fake 2 MB RAM at 0x08800000 stands in for
 * psprecomp's memory. */
#include "../src/texpack.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...) \
    do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define RAM_BASE 0x08800000u
#define RAM_SIZE (2u << 20)
static uint8_t *ram;

void *psp_mem_ptr(uint32_t addr, uint32_t size) {
    if (addr < RAM_BASE || addr - RAM_BASE > RAM_SIZE || size > RAM_SIZE - (addr - RAM_BASE)) return NULL;
    return ram + (addr - RAM_BASE);
}

static void fill(uint8_t *p, size_t n) {
    uint32_t x = 12345;
    for (size_t i = 0; i < n; i++) { x = x * 1103515245u + 12345u; p[i] = (uint8_t)(x >> 16); }
}

static psp_draw_state tex(uint32_t addr, int bw, int w, int h, int fmt) {
    psp_draw_state st;
    memset(&st, 0, sizeof st);
    st.tex_addr = addr;
    st.tex_bw = bw;
    st.tex_w = w;
    st.tex_h = h;
    st.tex_fmt = fmt;
    return st;
}

/* The data hash of `st` with one RAM byte changed: whether that byte counts. */
static int counts(const psp_draw_state *st, int max_v, uint32_t off) {
    uint64_t ck;
    uint32_t a, b;
    bpr_pack_key(st, max_v, &ck, &a);
    ram[off] ^= 0x5A;
    bpr_pack_key(st, max_v, &ck, &b);
    ram[off] ^= 0x5A;
    return a != b;
}

static const char *find(uint64_t ck, uint32_t h, int *filter) {
    int w = 16, hh = 16;
    return bpr_pack_find(ck, h, filter, &w, &hh);
}

static int write_ini(const char *text) {
    FILE *f = fopen("textures.ini", "w");
    if (!f) return 0;
    fputs(text, f);
    fclose(f);
    return 1;
}

int main(void) {
    ram = malloc(RAM_SIZE);
    if (!ram) return 1;
    fill(ram, RAM_SIZE);

    /* Hashes. Expected values come from xxHash's reference code and PPSSPP's
     * quick hash, run on the same bytes. */
    CHECK(bpr_xxh32("", 0, 0) == 0x02CC5D05u, "xxh32 of nothing");
    CHECK(bpr_xxh64("", 0, 0) == 0xEF46DB3751D8E999ull, "xxh64 of nothing");
    CHECK(bpr_xxh32(ram, 100, 0xBACD7814u) == 0xBE94D2F3u, "xxh32: %08x", bpr_xxh32(ram, 100, 0xBACD7814u));
    CHECK(bpr_xxh64(ram, 100, 0xBACD7814u) == 0xAC22D6E56E1E1062ull, "xxh64");
    CHECK(bpr_quick_hash(ram, 128, 1) == 0x442F56BAu, "quick, aligned blocks: %08x", bpr_quick_hash(ram, 128, 1));
    CHECK(bpr_quick_hash(ram + 4, 100, 0) == 0xE7C6A3F3u, "quick, word pairs: %08x", bpr_quick_hash(ram + 4, 100, 0));

    /* Cache key: address << 32, then the size's logs; a palette's hash xored in. */
    psp_draw_state st = tex(RAM_BASE, 128, 128, 128, PSP_TPSM_8888);
    uint64_t ck;
    uint32_t h;
    CHECK(bpr_pack_key(&st, 0, &ck, &h) && ck == 0x0880000000000707ull, "key %016llx", (unsigned long long)ck);
    CHECK(h == bpr_quick_hash(ram, 128 * 128 * 4, 1), "rows that run on hash as one span");
    uint8_t clut[64];
    fill(clut, sizeof clut);
    psp_draw_state pal = tex(RAM_BASE, 128, 128, 128, PSP_TPSM_T8);
    pal.clut = clut;
    pal.clut_cmode = 3;
    pal.clut_load_bytes = pal.clut_max_bytes = 64;
    bpr_pack_key(&pal, 0, &ck, &h);
    CHECK(ck == (0x0880000000000707ull ^ bpr_xxh32(clut, 64, 0xC0108888u) ^ 0xC5000003u), "palette key");

    /* Data hash: a texture narrower than its buffer hashes its rows only. */
    st = tex(RAM_BASE, 128, 64, 64, PSP_TPSM_8888);
    CHECK(counts(&st, 0, 10) && !counts(&st, 0, 300), "bytes past a row's end don't count");
    /* A 512-tall texture drawn in through mode hashes as far down as the
     * draw reaches, 272 rows at least; drawn transformed, all of it. */
    st = tex(RAM_BASE, 64, 64, 512, PSP_TPSM_8888);
    CHECK(!counts(&st, 100, 300 * 256) && counts(&st, 100, 271 * 256), "through mode: 272 rows");
    CHECK(counts(&st, 400, 399 * 256) && !counts(&st, 400, 400 * 256), "through mode: to the draw's V");
    CHECK(counts(&st, -1, 300 * 256), "transformed: the whole texture");

    /* textures.ini. */
    const char *const root[] = { "0b0000000000000000000001.png", "notahash.png", "0b0000000000000000000001.txt",
                                 "0c0000000000000000000002.png" };
    const char *err;
    CHECK(write_ini("[options]\nversion = 1\n"), "write ini");
    CHECK(bpr_pack_open(".", NULL, 0, &err) != 0 && strstr(err, "not specified"), "no hash type: refused");
    CHECK(write_ini("[options]\nhash = md5\n"), "write ini");
    CHECK(bpr_pack_open(".", NULL, 0, &err) != 0 && strstr(err, "unsupported"), "unknown hash type: refused");
    CHECK(write_ini("\xEF\xBB\xBF[options]\n"         /* a UTF-8 BOM, as Notepad writes */
                    "hash = quick\n"
                    "ignoreAddress = true\n"
                    "[hashes]\n"
                    "0880000000000707deadbeef = a.png # a comment\n"
                    "0000000000000707 = size.png\n"
                    "099000000000030300000000_1 = mip1.png\n"
                    "000000000000000000001234 = textures\\byhash.png\n"
                    "0aa00000000000000000abcd =\n"
                    "0c0000000000000000000002 = over.png\n"
                    "[filtering]\n"
                    "0880000000000707deadbeef = nearest\n"
                    "0000000000000000 = linear\n"
                    "[hashranges]\n"
                    "0x08800000,512,512 = 480,272\n"
                    "08800000,64,64 = 128,128\n"), "write ini");
    CHECK(bpr_pack_open(".", root, 4, &err) == 0 && bpr_pack_active(), "pack opens: %s", err ? err : "");
    int filter;
    const char *f = find(0x0880000000000707ull, 0xDEADBEEFu, &filter);
    CHECK(f && !strcmp(f, "a.png") && filter == 1, "exact key, its own filter");
    f = find(0x0770000000000707ull, 0x55u, &filter);
    CHECK(f && !strcmp(f, "size.png") && filter == 2, "size-only wildcard, the global filter");
    /* Also shows ignoreAddress is forced off with the quick hash: masked to
     * its low half, this key would find nothing. */
    f = find(0x0990000000000303ull, 0x77u, &filter);
    CHECK(f && !*f, "a key with no level 0 leaves the texture alone");
    f = find(0x0123000000000000ull, 0x1234u, &filter);
    CHECK(f && !strcmp(f, "textures/byhash.png"), "hash-only wildcard, slashes made forward");
    f = find(0x0B00000000000000ull, 1u, &filter);
    CHECK(f && !strcmp(f, root[0]), "hash-named file in the root");
    f = find(0x0AA0000000000000ull, 0xABCDu, &filter);
    CHECK(f && !*f && filter == 0, "an empty name leaves the texture alone, unfiltered");
    f = find(0x0C00000000000000ull, 2u, &filter);
    CHECK(f && !strcmp(f, "over.png"), "the ini wins over a root file");
    CHECK(!find(0x0DD0000000000999ull, 9u, &filter) && filter == 2, "an unknown key finds nothing, still filtered");
    int w = 512, hh = 512;
    bpr_pack_find(0x0880000000000909ull, 0, &filter, &w, &hh);
    CHECK(w == 480 && hh == 272, "hashrange: %dx%d", w, hh);
    w = hh = 64;
    bpr_pack_find(0x0880000000000606ull, 0, &filter, &w, &hh);
    CHECK(w == 64 && hh == 64, "a hashrange bigger than the texture is ignored");
    st = tex(RAM_BASE, 512, 512, 512, PSP_TPSM_8888);
    CHECK(!counts(&st, -1, 300 * 2048) && !counts(&st, -1, 1920) && counts(&st, -1, 1919),
          "hashrange limits the data hash to 480x272");
    char name[25];
    bpr_pack_name(0x0880000000000707ull, 0xDEADBEEFu, name);
    CHECK(!strcmp(name, "0880000000000707deadbeef"), "name %s", name);
    bpr_pack_close();
    remove("textures.ini");
    CHECK(!bpr_pack_active() && bpr_pack_open("no-such-dir", NULL, 0, &err) != 0, "nothing to replace: refused");

    free(ram);
    if (failures) printf("%d failures\n", failures);
    else printf("texpack: all passed\n");
    return failures != 0;
}
