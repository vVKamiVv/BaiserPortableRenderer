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

/* Loads the pack in `dir`: textures.ini if there is one, and the `nroot`
 * hash-named image files in its root (names only). Returns 0 when there is
 * something to replace; on failure *error says why. */
int bpr_pack_open(const char *dir, const char *const *root, int nroot, const char **error);
int bpr_pack_active(void);
void bpr_pack_close(void);

/* PPSSPP's 64-bit cache key (address, size, palette hash) and 32-bit data
 * hash for the texture `st` names. max_v: the largest V of the draw's
 * vertices in through mode, 0 otherwise. Returns 0 if the data can't be read. */
int bpr_pack_key(const psp_draw_state *st, int max_v, uint64_t *cachekey, uint32_t *hash);

/* The pack's image for a key, relative to the pack's folder; "" when the
 * pack says to leave the texture as it is; NULL when it names none.
 * *filter: 0 the game's, 1 nearest, 2 linear ([filtering]). *w, *h: the
 * part of the texture the image stands for ([hashranges]), given the
 * texture's size in. */
const char *bpr_pack_find(uint64_t cachekey, uint32_t hash, int *filter, int *w, int *h);

/* The name PPSSPP gives a key's image (without extension), as dumps use. */
void bpr_pack_name(uint64_t cachekey, uint32_t hash, char out[25]);

/* The hashes, exposed for tests. quick: PPSSPP's "quick" texture hash;
 * `aligned` is whether the data starts on 16 bytes. */
uint32_t bpr_quick_hash(const void *p, uint32_t size, int aligned);
uint32_t bpr_xxh32(const void *p, size_t n, uint32_t seed);
uint64_t bpr_xxh64(const void *p, size_t n, uint64_t seed);

#endif
