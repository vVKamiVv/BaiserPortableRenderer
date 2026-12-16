/* SPDX-License-Identifier: MPL-2.0 */
/* Texture-pack rules: the hashes against vectors from xxHash's reference
 * code and PPSSPP's quick hash, the cache key and data hash a texture gets,
 * and textures.ini's lookups. A fake 2 MB RAM at 0x08800000 stands in for
 * psprecomp's memory. */
#include "../src/texpack.h"
#include "miniz.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(d) _mkdir(d)
#define remove_dir(d) _rmdir(d)
#else
#include <sys/stat.h>
#include <unistd.h>
#define make_dir(d) mkdir(d, 0755)
#define remove_dir(d) rmdir(d)
#endif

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
    bpr_pack_key(0, st, max_v, &ck, &a);
    ram[off] ^= 0x5A;
    bpr_pack_key(0, st, max_v, &ck, &b);
    ram[off] ^= 0x5A;
    return a != b;
}

static int g_nlev;

static const char *find(uint64_t ck, uint32_t h, int *filter) {
    int w = 16, hh = 16;
    const char *const *f = bpr_pack_find(0, ck, h, filter, &w, &hh, &g_nlev);
    return f ? f[0] : NULL;
}

static int write_file(const char *name, const void *d, size_t n) {
    FILE *f = fopen(name, "wb");
    if (!f) return 0;
    const int ok = fwrite(d, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static int write_ini_at(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    fputs(text, f);
    fclose(f);
    return 1;
}

static int write_ini(const char *text) { return write_ini_at("textures.ini", text); }

/* A PNG chunk appended at png + *n (length, type, data, CRC). */
static void chunk(uint8_t *png, size_t *n, const char *type, const uint8_t *data, uint32_t len) {
    uint8_t *c = png + *n;
    c[0] = (uint8_t)(len >> 24); c[1] = (uint8_t)(len >> 16); c[2] = (uint8_t)(len >> 8); c[3] = (uint8_t)len;
    memcpy(c + 4, type, 4);
    if (len) memcpy(c + 8, data, len);
    const mz_ulong crc = mz_crc32(mz_crc32(0, NULL, 0), c + 4, len + 4);
    c[8 + len] = (uint8_t)(crc >> 24); c[9 + len] = (uint8_t)(crc >> 16); c[10 + len] = (uint8_t)(crc >> 8); c[11 + len] = (uint8_t)crc;
    *n += 12 + len;
}

/* A w x h 8-bit RGBA PNG whose IDAT is `raw` (rows with filter bytes) zlib-packed, maybe with a
 * chunk named `first` before IHDR or `after` after it. */
static size_t make_png(uint8_t *png, uint32_t w, uint32_t h, const uint8_t *raw, size_t raw_n, const char *first,
                       const char *after) {
    static const uint8_t junk[8] = { 0, 0, 0, 1, 0, 0, 0, 1 };
    size_t n = 8;
    memcpy(png, "\x89PNG\r\n\x1a\n", 8);
    if (first) chunk(png, &n, first, junk, 8);
    uint8_t ihdr[13] = { (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w,
                         (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h, 8, 6, 0, 0, 0 };
    chunk(png, &n, "IHDR", ihdr, 13);
    if (after) chunk(png, &n, after, junk, 0);
    mz_ulong zn = (mz_ulong)mz_compressBound((mz_ulong)raw_n);
    uint8_t *z = malloc(zn);
    mz_compress(z, &zn, raw, (mz_ulong)raw_n);
    chunk(png, &n, "IDAT", z, (uint32_t)zn);
    free(z);
    chunk(png, &n, "IEND", NULL, 0);
    return n;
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
    CHECK(bpr_pack_key(0, &st, 0, &ck, &h) && ck == 0x0880000000000707ull, "key %016llx", (unsigned long long)ck);
    CHECK(h == bpr_quick_hash(ram, 128 * 128 * 4, 1), "rows that run on hash as one span");
    uint8_t clut[64];
    fill(clut, sizeof clut);
    psp_draw_state pal = tex(RAM_BASE, 128, 128, 128, PSP_TPSM_T8);
    pal.clut = clut;
    pal.clut_cmode = 3;
    pal.clut_load_bytes = pal.clut_max_bytes = 64;
    bpr_pack_key(0, &pal, 0, &ck, &h);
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
    CHECK(bpr_pack_open(".", NULL, 0, NULL, &err) != 0 && strstr(err, "not specified"), "no hash type: refused");
    CHECK(write_ini("[options]\nhash = md5\n"), "write ini");
    CHECK(bpr_pack_open(".", NULL, 0, NULL, &err) != 0 && strstr(err, "unsupported"), "unknown hash type: refused");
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
    CHECK(bpr_pack_open(".", root, 4, NULL, &err) == 0 && bpr_pack_active(), "pack opens: %s", err ? err : "");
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
    bpr_pack_find(0, 0x0880000000000909ull, 0, &filter, &w, &hh, &g_nlev);
    CHECK(w == 480 && hh == 272, "hashrange: %dx%d", w, hh);
    w = hh = 64;
    bpr_pack_find(0, 0x0880000000000606ull, 0, &filter, &w, &hh, &g_nlev);
    CHECK(w == 64 && hh == 64, "a hashrange bigger than the texture is ignored");
    st = tex(RAM_BASE, 512, 512, 512, PSP_TPSM_8888);
    CHECK(!counts(&st, -1, 300 * 2048) && !counts(&st, -1, 1920) && counts(&st, -1, 1919),
          "hashrange limits the data hash to 480x272");
    char name[25];
    bpr_pack_name(0x0880000000000707ull, 0xDEADBEEFu, name);
    CHECK(!strcmp(name, "0880000000000707deadbeef"), "name %s", name);
    CHECK(!bpr_pack_video(0), "videos left alone by default");
    bpr_pack_close();

    /* Levels: hash_N up to the first gap, or an empty name; [games]: a
     * per-game file whose names replace textures.ini's for its keys. */
    CHECK(write_ini("[options]\nhash = xxh64\nvideo = 1\nskipLastDXT1Blocks128x64 = 1\n"
                    "[games]\nULUS10432 = persona.ini\nULJS00000 = missing.ini\nULES00000 = nohash.ini\n"
                    "[hashes]\n"
                    "0d0000000000000000000001 = l0.png\n0d0000000000000000000001_1 = l1.png\n"
                    "0d0000000000000000000001_2 = l2.png\n0d0000000000000000000001_4 = l4.png\n"
                    "0d0000000000000000000002 = m0.png\n0d0000000000000000000002_1 =\n"
                    "0d0000000000000000000002_2 = m2.png\n"
                    "0880000000000707deadbeef = a.png\n0880000000000707deadbeef_1 = a1.png\n"), "write ini");
    static const char game[] = "[options]\nhash =\n[hashes]\n0880000000000707deadbeef = b.png\n";
    CHECK(write_file("persona.ini", game, sizeof game - 1), "write game ini");
    CHECK(bpr_pack_open(".", NULL, 0, "ulus10432", &err) == 0, "pack with [games] opens: %s", err ? err : "");
    f = find(0x0D00000000000000ull, 1u, &filter);
    CHECK(f && !strcmp(f, "l0.png") && g_nlev == 3, "levels to the first gap: %d", g_nlev);
    f = find(0x0D00000000000000ull, 2u, &filter);
    CHECK(f && !strcmp(f, "m0.png") && g_nlev == 1, "an empty level name ends the list: %d", g_nlev);
    f = find(0x0880000000000707ull, 0xDEADBEEFu, &filter);
    CHECK(f && !strcmp(f, "b.png") && g_nlev == 1, "the [games] file's names replace the key's whole list");
    CHECK(bpr_pack_video(0), "video = 1");
    st = tex(RAM_BASE, 128, 128, 64, PSP_TPSM_DXT1);
    CHECK(counts(&st, 0, 4087) && !counts(&st, 0, 4090), "skipLastDXT1Blocks128x64 leaves the last block out");
    st = tex(RAM_BASE, 128, 128, 128, PSP_TPSM_DXT1);
    CHECK(counts(&st, 0, 8190), "...only at 128x64");
    bpr_pack_close();
    CHECK(bpr_pack_open(".", NULL, 0, "ULJS00000", &err) != 0 && strstr(err, "missing"), "a missing [games] file refuses the pack");
    static const char nohash[] = "[hashes]\n0880000000000707deadbeef = c.png\n";
    CHECK(write_file("nohash.ini", nohash, sizeof nohash - 1), "write game ini");
    CHECK(bpr_pack_open(".", NULL, 0, "ULES00000", &err) == 0 && (f = find(0x0880000000000707ull, 0xDEADBEEFu, &filter)) &&
          !strcmp(f, "c.png"), "a [games] file may leave the hash type out: %s", err ? err : "");
    bpr_pack_close();
    remove("persona.ini");
    remove("nohash.ini");
    remove("textures.ini");

    /* reduceHash: a part between 0 and 1 is kept; past it (or 0 or below) the default half, so
     * the hash never reads past the texture. Names that leave the pack are refused. */
    CHECK(write_ini("[options]\nhash = xxh32\nreduceHash = true\n"
                    "[reducehashranges]\n64,64 = 4.0\n32,32 = -1\n16,16 = 0.25\n"
                    "[hashes]\n"
                    "0e0000000000000000000005 = ../up.png\n0e0000000000000000000006 = C:/drive.png\n"
                    "0e0000000000000000000007 = /root.png\n0e0000000000000000000008 = sub\\..\\..\\up.png\n"
                    "0e0000000000000000000009 = sub/ok.png\n"), "write ini");
    CHECK(bpr_pack_open(".", NULL, 0, NULL, &err) == 0, "reduce pack opens: %s", err ? err : "");
    st = tex(RAM_BASE, 64, 64, 64, PSP_TPSM_8888);
    CHECK(counts(&st, 0, 100) && !counts(&st, 0, 9000), "reduce 4.0: the default half, not four textures' worth");
    st = tex(RAM_BASE, 32, 32, 32, PSP_TPSM_8888);
    CHECK(counts(&st, 0, 100) && !counts(&st, 0, 2100), "reduce -1: the default half");
    st = tex(RAM_BASE, 16, 16, 16, PSP_TPSM_8888);
    CHECK(counts(&st, 0, 200) && !counts(&st, 0, 300), "reduce 0.25: a quarter");
    CHECK(!find(0x0E00000000000000ull, 5u, &filter) && !find(0x0E00000000000000ull, 6u, &filter) &&
          !find(0x0E00000000000000ull, 7u, &filter) && !find(0x0E00000000000000ull, 8u, &filter),
          "names outside the pack are refused");
    f = find(0x0E00000000000000ull, 9u, &filter);
    CHECK(f && !strcmp(f, "sub/ok.png"), "a name inside it is kept");
    bpr_pack_close();
    CHECK(write_ini("[options]\nhash = xxh32\n[games]\nULUS10432 = ../outside.ini\n"), "write ini");
    CHECK(bpr_pack_open(".", NULL, 0, "ULUS10432", &err) != 0 && strstr(err, "outside"), "a [games] file outside the pack is refused");
    remove("textures.ini");

    /* textures.zip wins over the folder: its root's hash-named files, any case. */
    mz_zip_archive zip;
    memset(&zip, 0, sizeof zip);
    static const char zini[] = "[options]\nhash = xxh32\n";
    CHECK(mz_zip_writer_init_file(&zip, "textures.zip", 0) &&
          mz_zip_writer_add_mem(&zip, "textures.ini", zini, sizeof zini - 1, MZ_DEFAULT_COMPRESSION) &&
          mz_zip_writer_add_mem(&zip, "0e0000000000000000000003.png", "png", 3, MZ_DEFAULT_COMPRESSION) &&
          mz_zip_writer_add_mem(&zip, "sub/0f0000000000000000000004.png", "png", 3, MZ_DEFAULT_COMPRESSION) &&
          mz_zip_writer_finalize_archive(&zip), "write zip");
    mz_zip_writer_end(&zip);
    CHECK(bpr_pack_open(".", root, 4, NULL, &err) == 0, "zip pack opens: %s", err ? err : "");
    CHECK(find(0x0E00000000000000ull, 3u, &filter) && !find(0x0F00000000000000ull, 4u, &filter) &&
          !find(0x0B00000000000000ull, 1u, &filter), "the zip's root only, not the folder's");
    size_t n;
    char *d = bpr_pack_read(0, "TEXTURES.INI", &n);
    CHECK(d && n == sizeof zini - 1 && !memcmp(d, zini, n), "files read from the zip, any case");
    free(d);
    bpr_pack_close();
    memset(&zip, 0, sizeof zip);
    CHECK(mz_zip_writer_init_file(&zip, "textures.zip", 0) &&
          mz_zip_writer_add_mem(&zip, "0e0000000000000000000003.png", "png", 3, 0) &&
          mz_zip_writer_finalize_archive(&zip), "write zip");
    mz_zip_writer_end(&zip);
    CHECK(bpr_pack_open(".", NULL, 0, NULL, &err) != 0 && strstr(err, "no textures.ini"), "a zip needs textures.ini");
    remove("textures.zip");

    /* A zip file that unpacks past BPR_PACK_FILE_MAX (zeros: a few hundred KB packed) isn't
     * unpacked; one cut short (or not a zip) refuses the pack, not the folder beside it instead. */
    {
        const size_t big_n = BPR_PACK_FILE_MAX + 1;
        uint8_t *big = calloc(big_n, 1);
        memset(&zip, 0, sizeof zip);
        CHECK(big && mz_zip_writer_init_file(&zip, "textures.zip", 0) &&
              mz_zip_writer_add_mem(&zip, "textures.ini", zini, sizeof zini - 1, 0) &&
              mz_zip_writer_add_mem(&zip, "big.png", big, big_n, MZ_BEST_SPEED) &&
              mz_zip_writer_finalize_archive(&zip), "write a zip with a large file");
        mz_zip_writer_end(&zip);
        free(big);
        CHECK(bpr_pack_open(".", NULL, 0, NULL, &err) == 0, "large-file zip opens: %s", err ? err : "");
        d = bpr_pack_read(0, "big.png", &n);
        CHECK(!d, "a file past the limit isn't unpacked");
        free(d);
        bpr_pack_close();
        CHECK(write_file("textures.zip", "PK\x03\x04 cut short", 15) && write_ini(zini), "write a broken zip");
        CHECK(bpr_pack_open(".", NULL, 0, NULL, &err) != 0 && strstr(err, "textures.zip"), "a broken textures.zip is refused");
        remove("textures.zip");
        remove("textures.ini");
    }

    /* Two packs: each keys a texture with its own settings, the first that
     * names it wins, and the second still has what only it names. */
    st = tex(RAM_BASE, 128, 128, 128, PSP_TPSM_8888);
    const uint32_t hx = bpr_xxh32(ram, 128 * 128 * 4, 0xBACD7814u), hq = bpr_quick_hash(ram, 128 * 128 * 4, 1);
    psp_draw_state st2 = tex(RAM_BASE + 0x10000, 64, 64, 64, PSP_TPSM_8888);
    char ini[512];
    make_dir("packA");
    make_dir("packB");
    snprintf(ini, sizeof ini, "[options]\nhash = xxh32\n[hashes]\n0880000000000707%08x = first.png\n", (unsigned)hx);
    CHECK(write_ini_at("packA/textures.ini", ini), "write ini A");
    snprintf(ini, sizeof ini, "[options]\nhash = quick\nvideo = 1\n[hashes]\n0880000000000707%08x = second.png\n"
             "0000000000000606 = only.png\n[filtering]\n0000000000000707 = nearest\n", (unsigned)hq);
    CHECK(write_ini_at("packB/textures.ini", ini), "write ini B");
    CHECK(write_file("packB/only.png", "B", 1), "write packB/only.png");
    CHECK(bpr_pack_open("packA", NULL, 0, NULL, &err) == 0 && bpr_pack_open("packB", NULL, 0, NULL, &err) == 0 &&
          bpr_pack_active() == 2, "two packs open: %s", err ? err : "");
    CHECK(bpr_pack_key(0, &st, 0, &ck, &h) && h == hx && bpr_pack_key(1, &st, 0, &ck, &h) && h == hq,
          "each pack hashes with its own hash type");
    bpr_pack_hit hit;
    CHECK(bpr_pack_lookup(&st, 0, 0, &hit) && hit.pack == 0 && hit.files && !strcmp(hit.files[0], "first.png") &&
          hit.hash == hx && hit.filter == 0, "named in both: the first pack wins, with its own key");
    CHECK(bpr_pack_lookup(&st2, 0, 0, &hit) && hit.pack == 1 && hit.files && !strcmp(hit.files[0], "only.png") &&
          hit.hash == bpr_quick_hash(ram + 0x10000, 64 * 64 * 4, 1), "named in the second alone: the second's");
    d = bpr_pack_read(hit.pack, hit.files[0], &n);
    CHECK(d && n == 1 && *d == 'B' && !bpr_pack_read(0, "only.png", &n), "files read from their own pack");
    free(d);
    CHECK(bpr_pack_lookup(&st, 0, 1, &hit) && hit.pack == 1 && !strcmp(hit.files[0], "second.png") && hit.filter == 1,
          "a video's frame: only a pack with video = 1 looks");
    st2.tex_addr = RAM_BASE + 0x20000;
    st2.tex_w = st2.tex_h = 128;
    CHECK(bpr_pack_lookup(&st2, 0, 0, &hit) && !hit.files && hit.pack == 0 && hit.filter == 1,
          "named nowhere: the first pack's key, a later pack's [filtering]");
    bpr_pack_close();
    CHECK(bpr_pack_lookup(&st, 0, 0, &hit) && !hit.files && hit.hash == hq, "no pack: keyed with the defaults, for dumps");
    remove("packA/textures.ini");
    remove("packB/textures.ini");
    remove("packB/only.png");
    remove_dir("packA");
    remove_dir("packB");

    /* DDS: BC1, 8x8 with two levels; each block all colour 0, red. */
    uint8_t dds[128 + 5 * 8] = { 'D', 'D', 'S', ' ' };
    put32(dds + 12, 8);
    put32(dds + 16, 8);
    put32(dds + 28, 2);
    put32(dds + 80, 4);
    memcpy(dds + 84, "DXT1", 4);
    for (int i = 0; i < 5; i++) { dds[128 + 8 * i] = 0x00; dds[129 + 8 * i] = 0xF8; }
    int iw, ih;
    CHECK(bpr_image_levels(dds, sizeof dds) == 2, "DDS levels");
    uint32_t *px = bpr_image_decode(dds, sizeof dds, 1, &iw, &ih);
    CHECK(px && iw == 4 && ih == 4 && px[0] == 0xFF0000FFu && px[15] == 0xFF0000FFu, "DDS level 1: %08x", px ? px[0] : 0);
    free(px);
    CHECK(!bpr_image_decode(dds, sizeof dds - 1, 1, &iw, &ih), "a cut-short DDS is refused");
    put32(dds + 28, 0xFFFFFFFFu);
    CHECK(bpr_image_levels(dds, sizeof dds) == 0, "a DDS with a negative level count is refused");
    put32(dds + 28, 1);
    put32(dds + 12, 16384);
    put32(dds + 16, 16384);
    CHECK(bpr_image_levels(dds, sizeof dds) == 0, "a DDS past BPR_IMAGE_MAX_PX is refused");

    /* PNG, checked before SDL's decoder sees it: IHDR first, within the pixel limit, and data that
     * inflates to no more than the rows IHDR names (the decoder grows its buffer to whatever it is). */
    {
        static uint8_t png[1 << 16];
        uint8_t rows[2 * (1 + 2 * 4)] = { 0 };
        size_t pn = make_png(png, 2, 2, rows, sizeof rows, NULL, NULL);
        CHECK(bpr_png_fits(png, pn), "a 2x2 PNG fits");
        png[33 + 8] = 0x88;             /* the IDAT's zlib header: a 64 KB window, which stb takes */
        png[33 + 9] = 0x1C;
        CHECK(!bpr_png_fits(png, pn), "data this can't inflate is refused");
        pn = make_png(png, 2, 2, rows, sizeof rows, NULL, NULL);
        png[33] = 0x3F, png[34] = png[35] = png[36] = 0xFF;   /* the IDAT claims 1 GB the file doesn't hold */
        CHECK(!bpr_png_fits(png, pn), "a chunk past the file's end is refused");
        pn = make_png(png, 2, 2, rows, sizeof rows, "CgBI", NULL);
        CHECK(!bpr_png_fits(png, pn), "a chunk before IHDR is refused");
        pn = make_png(png, 2, 2, rows, sizeof rows, NULL, "CgBI");
        CHECK(!bpr_png_fits(png, pn), "a CgBI chunk after IHDR is refused");
        pn = make_png(png, 16384, 16384, rows, sizeof rows, NULL, NULL);
        CHECK(!bpr_png_fits(png, pn), "a PNG past BPR_IMAGE_MAX_PX is refused");
        uint8_t *zeros = calloc(1u << 20, 1);
        pn = make_png(png, 1, 1, zeros, 1u << 20, NULL, NULL);
        free(zeros);
        CHECK(pn < sizeof png && !bpr_png_fits(png, pn), "a 1x1 PNG whose data inflates to 1 MB is refused");
    }

    /* ZIM: RGBA8888, raw and zlib. */
    uint8_t zim[16 + 8] = { 'Z', 'I', 'M', 'G' };
    put32(zim + 4, 2);
    put32(zim + 8, 1);
    put32(zim + 16, 0x11223344u);
    put32(zim + 20, 0x55667788u);
    px = bpr_image_decode(zim, sizeof zim, 0, &iw, &ih);
    CHECK(px && iw == 2 && ih == 1 && px[1] == 0x55667788u, "raw ZIM");
    free(px);
    uint8_t zz[64];
    mz_ulong zn = sizeof zz - 16;
    memcpy(zz, zim, 16);
    put32(zz + 12, 0x100);
    CHECK(mz_compress(zz + 16, &zn, zim + 16, 8) == MZ_OK, "compress");
    px = bpr_image_decode(zz, 16 + zn, 0, &iw, &ih);
    CHECK(px && px[0] == 0x11223344u && px[1] == 0x55667788u && bpr_image_levels(zz, 16 + zn) == 1, "zlib ZIM");
    free(px);
    put32(zim + 4, 16384);
    put32(zim + 8, 16384);
    CHECK(bpr_image_levels(zim, sizeof zim) == 0 && !bpr_image_decode(zim, sizeof zim, 0, &iw, &ih),
          "a ZIM past BPR_IMAGE_MAX_PX is refused before any memory is taken");
    CHECK(!bpr_image_decode((const uint8_t *)"nothing at all", 14, 0, &iw, &ih) && !bpr_image_levels((const uint8_t *)"x", 1),
          "not an image: refused");
    CHECK(!bpr_pack_active() && bpr_pack_open("no-such-dir", NULL, 0, NULL, &err) != 0, "nothing to replace: refused");

    /* A pack folder whose name is outside Windows' ANSI code page: its files and
     * its textures.zip are read through the UTF-8 path the host passes. */
    {
        static const char dir[] = "pack-\xC3\xA9\xE2\x80\x93\xE6\x9C\xA8";    /* pack-, e acute, en dash, a CJK character */
#ifdef _WIN32
        _wmkdir(L"pack-\u00E9\u2013\u6728");
#else
        make_dir(dir);
#endif
        static const char uini[] = "[options]\nhash = quick\n";
        static const char zini2[] = "[options]\nhash = quick\n# zip\n";
        char ini_path[256], zip_path[256];
        snprintf(ini_path, sizeof ini_path, "%s/textures.ini", dir);
        snprintf(zip_path, sizeof zip_path, "%s/textures.zip", dir);
        FILE *fu = bpr_fopen(ini_path, "wb");
        CHECK(fu && fwrite(uini, 1, sizeof uini - 1, fu) == sizeof uini - 1, "write the folder's ini");
        if (fu) fclose(fu);
        CHECK(bpr_pack_open(dir, NULL, 0, NULL, &err) == 0, "a non-ASCII folder's pack opens: %s", err ? err : "");
        size_t un;
        char *ud = bpr_pack_read(0, "textures.ini", &un);
        CHECK(ud && un == sizeof uini - 1, "its files read");
        free(ud);
        bpr_pack_close();
        mz_zip_archive uz;
        memset(&uz, 0, sizeof uz);
        fu = bpr_fopen(zip_path, "wb");
        CHECK(fu && mz_zip_writer_init_cfile(&uz, fu, 0) &&
              mz_zip_writer_add_mem(&uz, "textures.ini", zini2, sizeof zini2 - 1, 0) &&
              mz_zip_writer_finalize_archive(&uz), "write its zip");
        mz_zip_writer_end(&uz);
        if (fu) fclose(fu);
        CHECK(bpr_pack_open(dir, NULL, 0, NULL, &err) == 0, "a non-ASCII folder's zip opens: %s", err ? err : "");
        ud = bpr_pack_read(0, "textures.ini", &un);
        CHECK(ud && un == sizeof zini2 - 1 && !memcmp(ud, zini2, un), "read from the zip, not the folder");
        free(ud);
        bpr_pack_close();
#ifdef _WIN32
        _wremove(L"pack-\u00E9\u2013\u6728/textures.ini");
        _wremove(L"pack-\u00E9\u2013\u6728/textures.zip");
        _wrmdir(L"pack-\u00E9\u2013\u6728");
#else
        remove(ini_path);
        remove(zip_path);
        remove_dir(dir);
#endif
    }

    free(ram);
    if (failures) printf("%d failures\n", failures);
    else printf("texpack: all passed\n");
    return failures != 0;
}
