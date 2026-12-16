/* SPDX-License-Identifier: MPL-2.0 */
/* Texture replacement packs in PPSSPP's format: a folder with textures.ini
 * and images, keyed by the texture's address, palette and data the way
 * PPSSPP keys them, so packs made for PPSSPP work unchanged. The rules were
 * read from PPSSPP's texture replacer and written fresh here. Pure C: the
 * images and the GPU are backend.c's. */
#ifndef BPR_TEXPACK_H
#define BPR_TEXPACK_H

#include "psprecomp/render.h"

#include <stddef.h>
#include <stdio.h>
#include <stdint.h>

/* The most image levels a key can name: hash, hash_1 ... hash_11. */
#define BPR_PACK_LEVELS 12

/* A pack's files come from anywhere: the largest image it may hold, decoded (8192 x 8192,
 * 256 MB), and the largest file it may hold, so a few bytes compressed can't claim more. */
#define BPR_IMAGE_MAX_PX (8192u * 8192u)
#define BPR_PACK_FILE_MAX ((size_t)BPR_IMAGE_MAX_PX * 4 + (2u << 20))   /* + room for an unpacked PNG's framing */

/* Several packs may be open at once, each with its own textures.ini
 * settings; the functions below take a pack's index, 0 for the first one
 * opened. An index past them stands for no pack: the default settings,
 * nothing to replace. */

/* Loads the pack in `dir` (a UTF-8 path) after the ones open: textures.zip
 * if there is one (it wins over the folder), else textures.ini and the
 * `nroot` hash-named image files in the folder's root (names only). game_id
 * (a disc ID such as "ULUS10432", or NULL) picks a per-game file from
 * [games]. Returns 0 when there is something to replace; on failure *error
 * says why and the pack is not added. */
int bpr_pack_open(const char *dir, const char *const *root, int nroot, const char *game_id, const char **error);
/* How many packs are open. */
int bpr_pack_active(void);
/* Closes them all. */
void bpr_pack_close(void);

/* A pack file's bytes (from the zip or the folder), malloc'd, or NULL; NULL too for a file
 * over BPR_PACK_FILE_MAX. */
void *bpr_pack_read(int pack, const char *file, size_t *size);

/* fopen for a UTF-8 path, on Windows too. */
FILE *bpr_fopen(const char *path, const char *mode);

/* [options] video: whether textures a video was decoded into are replaced
 * (and dumped). */
int bpr_pack_video(int pack);

/* PPSSPP's 64-bit cache key (address, size, palette hash) and 32-bit data
 * hash for the texture `st` names, under the pack's settings. max_v: the
 * largest V of the draw's vertices in through mode, 0 otherwise. Returns 0
 * if the data can't be read. */
int bpr_pack_key(int pack, const psp_draw_state *st, int max_v, uint64_t *cachekey, uint32_t *hash);

/* The pack's images for a key, level 0 first (*nlev of them), relative to
 * the pack; a single "" when the pack says to leave the texture as it is;
 * NULL when it names none. *filter: 0 the game's, 1 nearest, 2 linear
 * ([filtering]). *w, *h: the part of the texture the images stand for
 * ([hashranges]), given the texture's size in. */
const char *const *bpr_pack_find(int pack, uint64_t cachekey, uint32_t hash, int *filter, int *w, int *h, int *nlev);

/* The packs in order, each keying st with its own settings: the first that
 * names it wins. video: st holds a video's frame, which only packs with
 * [options] video look at. Returns 0 when no pack keyed it; with no pack
 * open, st is keyed with the default settings (for dumps). */
typedef struct {
    int pack;                   /* the winner, else the first pack that keyed st */
    uint64_t cachekey;          /* that pack's key, as bpr_pack_key gives it */
    uint32_t hash;
    int filter;                 /* the winner's, else the first [filtering] that names st */
    int w, h, nlev;             /* as bpr_pack_find gives them */
    const char *const *files;   /* the winner's images, as bpr_pack_find gives them; NULL: none */
} bpr_pack_hit;
int bpr_pack_lookup(const psp_draw_state *st, int max_v, int video, bpr_pack_hit *hit);

/* The name PPSSPP gives a key's image (without extension), as dumps use. */
void bpr_pack_name(uint64_t cachekey, uint32_t hash, char out[25]);

/* The hashes, exposed for tests. quick: PPSSPP's "quick" texture hash;
 * `aligned` is whether the data starts on 16 bytes. */
uint32_t bpr_quick_hash(const void *p, uint32_t size, int aligned);
uint32_t bpr_xxh32(const void *p, size_t n, uint32_t seed);
uint64_t bpr_xxh64(const void *p, size_t n, uint64_t seed);

/* Whether a PNG may be given to a decoder (SDL's stb_image grows its buffer to whatever the data
 * inflates to): IHDR first, within BPR_IMAGE_MAX_PX, and its IDAT data inflating to no more than
 * the rows that size needs. */
int bpr_png_fits(const uint8_t *d, size_t n);   /* data it can't inflate, or a CgBI chunk: refused */

/* DDS (BC1, BC2, BC3, BC7), KTX2 (Basis ETC1S or UASTC) and ZIM images
 * (image.c, ktx2.cpp): how many levels the file holds (0: not one of these,
 * or broken), and level `level` decoded to 0xAABBGGRR texels, malloc'd; NULL
 * for one over BPR_IMAGE_MAX_PX. */
int bpr_image_levels(const uint8_t *data, size_t n);
uint32_t *bpr_image_decode(const uint8_t *data, size_t n, int level, int *w, int *h);
int bpr_ktx2_levels(const uint8_t *data, size_t n);
uint32_t *bpr_ktx2_decode(const uint8_t *data, size_t n, int level, int *w, int *h);

#endif
