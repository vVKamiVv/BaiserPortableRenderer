/* Texture replacement packs in PPSSPP's format: a folder with textures.ini
 * and images, keyed by the texture's address, palette and data the way
 * PPSSPP keys them, so packs made for PPSSPP work unchanged. The rules were
 * read from PPSSPP's texture replacer and written fresh here. Pure C: the
 * images and the GPU are backend.c's. */
#ifndef BPR_TEXPACK_H
#define BPR_TEXPACK_H

#include "psprecomp/render.h"

#include <stddef.h>
#include <stdint.h>

/* The most image levels a key can name: hash, hash_1 ... hash_11. */
#define BPR_PACK_LEVELS 12

/* Loads the pack in `dir`: textures.zip if there is one (it wins over the
 * folder), else textures.ini and the `nroot` hash-named image files in the
 * folder's root (names only). game_id (a disc ID such as "ULUS10432", or
 * NULL) picks a per-game file from [games]. Returns 0 when there is
 * something to replace; on failure *error says why. */
int bpr_pack_open(const char *dir, const char *const *root, int nroot, const char *game_id, const char **error);
int bpr_pack_active(void);
void bpr_pack_close(void);

/* A pack file's bytes (from the zip or the folder), malloc'd, or NULL. */
void *bpr_pack_read(const char *file, size_t *size);

/* [options] video: whether textures a video was decoded into are replaced
 * (and dumped). */
int bpr_pack_video(void);

/* PPSSPP's 64-bit cache key (address, size, palette hash) and 32-bit data
 * hash for the texture `st` names. max_v: the largest V of the draw's
 * vertices in through mode, 0 otherwise. Returns 0 if the data can't be read. */
int bpr_pack_key(const psp_draw_state *st, int max_v, uint64_t *cachekey, uint32_t *hash);

/* The pack's images for a key, level 0 first (*nlev of them), relative to
 * the pack; a single "" when the pack says to leave the texture as it is;
 * NULL when it names none. *filter: 0 the game's, 1 nearest, 2 linear
 * ([filtering]). *w, *h: the part of the texture the images stand for
 * ([hashranges]), given the texture's size in. */
const char *const *bpr_pack_find(uint64_t cachekey, uint32_t hash, int *filter, int *w, int *h, int *nlev);

/* The name PPSSPP gives a key's image (without extension), as dumps use. */
void bpr_pack_name(uint64_t cachekey, uint32_t hash, char out[25]);

/* The hashes, exposed for tests. quick: PPSSPP's "quick" texture hash;
 * `aligned` is whether the data starts on 16 bytes. */
uint32_t bpr_quick_hash(const void *p, uint32_t size, int aligned);
uint32_t bpr_xxh32(const void *p, size_t n, uint32_t seed);
uint64_t bpr_xxh64(const void *p, size_t n, uint64_t seed);

/* DDS (BC1, BC2, BC3, BC7), KTX2 (Basis ETC1S or UASTC) and ZIM images
 * (image.c, ktx2.cpp): how many levels the file holds (0: not one of these,
 * or broken), and level `level` decoded to 0xAABBGGRR texels, malloc'd. */
int bpr_image_levels(const uint8_t *data, size_t n);
uint32_t *bpr_image_decode(const uint8_t *data, size_t n, int level, int *w, int *h);
int bpr_ktx2_levels(const uint8_t *data, size_t n);
uint32_t *bpr_ktx2_decode(const uint8_t *data, size_t n, int level, int *w, int *h);

#endif
