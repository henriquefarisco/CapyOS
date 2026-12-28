/*
 * userland/lib/capylibc-net/capy_brotli.h
 *
 * Pure C11 freestanding bounded Brotli (RFC 7932) decompressor for CapyOS.
 * Zero host libc, zero heap in ring-3 (lazy capy_mmap scratch arena), zero
 * large stack frames, strict output cap and fail-closed validation.
 */
#ifndef CAPY_NET_BROTLI_H
#define CAPY_NET_BROTLI_H

#include <stddef.h>
#include <stdint.h>

#define CAPY_BROTLI_OK            0
#define CAPY_BROTLI_ERR_INVAL    (-1)
#define CAPY_BROTLI_ERR_FORMAT   (-2)
#define CAPY_BROTLI_ERR_TRUNC    (-3)
#define CAPY_BROTLI_ERR_OVERFLOW (-4)
#define CAPY_BROTLI_ERR_MEM      (-5)

/* Decompress a complete RFC 7932 Brotli stream from `src[0..src_len-1]` into
 * `dst[0..dst_cap-1]`. Rejects truncated, malformed, large-window (>24 bits),
 * or overflowing streams fail-closed. Writes decoded byte count to `*out_len`. */
int capy_brotli_decompress(const uint8_t *src, size_t src_len,
                           uint8_t *dst, size_t dst_cap,
                           size_t *out_len);

/* Internal helpers shared with capy_brotli_tables.c */
struct capy_br_len_code {
  uint16_t base;
  uint8_t extra;
};

extern const uint8_t capy_br_cl_order[18];
extern const uint8_t capy_br_ins_range[9];
extern const uint8_t capy_br_copy_range[9];
extern const struct capy_br_len_code capy_br_ins_codes[24];
extern const struct capy_br_len_code capy_br_copy_codes[24];
extern const uint8_t capy_br_dist_short_idx[16];
extern const int8_t capy_br_dist_short_off[16];

int capy_br_dict_transform(uint32_t copy_len, uint32_t word_idx,
                           uint8_t *dst, size_t dst_cap, size_t *out_len);

#endif /* CAPY_NET_BROTLI_H */
