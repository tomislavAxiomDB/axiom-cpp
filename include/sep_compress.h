#pragma once
// SEPARATOR-STREAM COMPRESSION, and why it gets its own knob.
//
// THE MEASUREMENT. Every Get calls BucketMetadata::find_candidate_page, which
// zstd-decompresses one chunk's separator stream and then linearly walks it. The
// one-entry chunk cache hits 0.2% -- exactly 1/nchunks, i.e. chance -- so the decompress
// is paid on essentially EVERY Get. perf on the quiesced sweep attributes, as a share of
// reader CPU:
//     HUF_readDTableX1_wksp   2.89%   <- Huffman DECODE-TABLE CONSTRUCTION
//     HUF_readStats_body      1.29%   <- Huffman header parsing
//     HUF_decompress4X1       2.17%
//     FSE_decompress_wksp     1.72%
// The first two, 4.2%, are table BUILD, not decoding. That cost is PER BLOCK, not per
// byte, so neither the reused DCtx (already in place, include/bucket_metadata.h:343) nor a
// smaller chunk can remove it -- shrinking chunks shrinks the stream but still pays one
// table build per Get. A two-point fit across chunk sizes 1024 and 256 put the walk at
// only ~3.9us of a 13.5us t_nondev, leaving a ~9.6us floor that chunk size cannot touch.
//
// THE LEVER. ZSTD_c_literalCompressionMode = ZSTD_lcm_uncompressed emits literals raw, so
// no Huffman table is written and the DECODER SKIPS THE REBUILD ENTIRELY.
// COST: worse compression on the separator stream (these are key prefixes, so genuinely
// compressible) -> more metadata bytes on disk AND in RAM, and metadata is already O(data).
// That is a real trade, which is why this is measured rather than assumed, and OFF by
// default: unset is byte-for-byte the previous ZSTD_compress call.
//
// SCOPE: separator streams ONLY. Data pages and the TRLMap segments keep their existing
// compression -- this must not silently change the on-disk data format.
//
// ZSTD_STATIC_LINKING_ONLY: literalCompressionMode is ZSTD_c_experimentalParam5 in zstd
// 1.5.5. We link libzstd_static, so the advanced API is available.
#ifndef ZSTD_STATIC_LINKING_ONLY
#define ZSTD_STATIC_LINKING_ONLY
#endif
#include <zstd.h>

#include <cstdlib>

namespace axiom {

inline bool SepNoHuffman() {
    static const bool on = [] {
        const char* e = std::getenv("AXIOM_SEP_NOHUF");
        return e && e[0] == '1';
    }();
    return on;
}

// Drop-in for ZSTD_compress on the separator stream. Returns the same value contract
// (compressed size, or a ZSTD error code testable with ZSTD_isError).
inline size_t CompressSeparators(void* dst, size_t dst_cap,
                                 const void* src, size_t src_size, int level) {
    if (!SepNoHuffman()) {
        return ZSTD_compress(dst, dst_cap, src, src_size, level);
    }
    // One CCtx per thread, reused: creating one per chunk would add allocator traffic to
    // the flush/merge path to save time on the read path, which is the wrong direction.
    struct TlCCtx {
        ZSTD_CCtx* c = nullptr;
        ~TlCCtx() { if (c) ZSTD_freeCCtx(c); }
    };
    static thread_local TlCCtx tl;
    if (tl.c == nullptr) tl.c = ZSTD_createCCtx();
    if (tl.c == nullptr) {
        // Allocation failed: fall back rather than fail the flush. A slower read path is
        // survivable; a failed chunk write is data loss.
        return ZSTD_compress(dst, dst_cap, src, src_size, level);
    }
    ZSTD_CCtx_reset(tl.c, ZSTD_reset_session_only);
    ZSTD_CCtx_setParameter(tl.c, ZSTD_c_compressionLevel, level);
    ZSTD_CCtx_setParameter(tl.c, ZSTD_c_literalCompressionMode,
                           ZSTD_lcm_uncompressed);
    return ZSTD_compress2(tl.c, dst, dst_cap, src, src_size);
}

}  // namespace axiom
