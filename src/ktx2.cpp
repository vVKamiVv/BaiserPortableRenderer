// SPDX-License-Identifier: MPL-2.0
// KTX2 images for texture packs, through Basis Universal's transcoder: one
// layer, Basis-supercompressed (ETC1S or UASTC), decoded to RGBA8. As
// PPSSPP's texture replacer reads them, ETC1S counts as opaque.

#include "basisu_transcoder.h"
extern "C" {
#include "texpack.h"                     // BPR_IMAGE_MAX_PX
}

#include <cstdint>
#include <cstdlib>
#include <mutex>

static bool open_ktx2(basist::ktx2_transcoder &t, const uint8_t *d, size_t n) {
    static std::once_flag once;
    std::call_once(once, basist::basisu_transcoder_init);
    return n <= UINT32_MAX && t.init(d, (uint32_t)n) && t.get_layers() <= 1 && t.get_faces() == 1 &&
           (t.is_etc1s() || t.is_uastc());
}

extern "C" int bpr_ktx2_levels(const uint8_t *d, size_t n) {
    basist::ktx2_transcoder t;
    return open_ktx2(t, d, n) ? (int)(t.get_levels() ? t.get_levels() : 1) : 0;
}

extern "C" uint32_t *bpr_ktx2_decode(const uint8_t *d, size_t n, int level, int *w, int *h) {
    basist::ktx2_transcoder t;
    basist::ktx2_image_level_info li;
    if (level < 0 || !open_ktx2(t, d, n) || !t.start_transcoding() || !t.get_image_level_info(li, (uint32_t)level, 0, 0) ||
        li.m_orig_width > 16384 || li.m_orig_height > 16384 ||    // as image.c: the transcoder leaves the size unbounded
        (uint64_t)li.m_orig_width * li.m_orig_height > BPR_IMAGE_MAX_PX)
        return nullptr;
    // Zstandard: the transcoder allocates the size the level claims before checking it, so it may
    // claim no more than the level's 4x4 blocks (16 bytes each, UASTC; ETC1S has no such size). One
    // 2D image a level: open_ktx2 takes no arrays or cube maps.
    if (t.get_header().m_supercompression_scheme == basist::KTX2_SS_ZSTANDARD &&
        t.get_level_index()[level].m_uncompressed_byte_length.get_uint64() >
            (uint64_t)((li.m_orig_width + 3) / 4) * ((li.m_orig_height + 3) / 4) * 16)
        return nullptr;
    const size_t px = (size_t)li.m_orig_width * li.m_orig_height;
    uint32_t *out = px ? static_cast<uint32_t *>(std::malloc(px * 4)) : nullptr;
    if (!out || !t.transcode_image_level((uint32_t)level, 0, 0, out, (uint32_t)px, basist::transcoder_texture_format::cTFRGBA32,
                                         0, li.m_orig_width, li.m_orig_height)) {
        std::free(out);
        return nullptr;
    }
    if (t.is_etc1s())
        for (size_t i = 0; i < px; i++) out[i] |= 0xFF000000u;
    *w = (int)li.m_orig_width;
    *h = (int)li.m_orig_height;
    return out;
}
