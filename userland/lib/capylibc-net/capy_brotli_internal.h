/*
 * userland/lib/capylibc-net/capy_brotli_internal.h
 *
 * Internal state & helpers for capy_brotli.c and capy_brotli_huff.c.
 * Allocated lazily via capy_mmap/calloc (zero large ring-3 stack objects).
 */
#ifndef CAPY_NET_BROTLI_INTERNAL_H
#define CAPY_NET_BROTLI_INTERNAL_H

#include "capy_brotli.h"

#define CAPY_BR_ROOT_BITS  8u
#define CAPY_BR_ROOT_SIZE  (1u << CAPY_BR_ROOT_BITS)
#define CAPY_BR_MAX_BITS   15u
#define CAPY_BR_MAX_ALPHA  704u
#define CAPY_BR_MAX_TREES  256u
/* 768 trees worst-case * ~1024 entries fits comfortably in 256K u32 (1 MiB). */
#define CAPY_BR_HT_CAP     (262144u * 2u)
#define CAPY_BR_LIT_CMAP   (CAPY_BR_MAX_TREES * 64u)
#define CAPY_BR_DIST_CMAP  (CAPY_BR_MAX_TREES * 4u)

struct capy_br_bits {
  const uint8_t *src;
  size_t len;
  size_t pos;
  uint64_t acc;
  uint32_t nbits;
};

struct capy_br_state {
  uint32_t ht_used;
  uint32_t ht[CAPY_BR_HT_CAP];
  uint8_t tmp_lens[CAPY_BR_MAX_ALPHA];
  uint8_t ctx_modes[CAPY_BR_MAX_TREES];
  uint8_t lit_cmap[CAPY_BR_LIT_CMAP];
  uint8_t dist_cmap[CAPY_BR_DIST_CMAP];
  uint32_t lit_trees[CAPY_BR_MAX_TREES];
  uint32_t cmd_trees[CAPY_BR_MAX_TREES];
  uint32_t dist_trees[CAPY_BR_MAX_TREES];
};

int capy_br_bits_read(struct capy_br_bits *b, uint32_t n, uint32_t *out);
uint32_t capy_br_bits_peek(struct capy_br_bits *b, uint32_t n);
int capy_br_bits_align_zero(struct capy_br_bits *b);
int capy_br_bits_skip_bytes(struct capy_br_bits *b, size_t n);
int capy_br_bits_copy_bytes(struct capy_br_bits *b, uint8_t *dst, size_t n);
int capy_br_bits_verify_eof(struct capy_br_bits *b);

int capy_br_read_tree(struct capy_br_bits *b, struct capy_br_state *s,
                      uint32_t alpha, uint32_t *out_off);
int capy_br_huff_read(struct capy_br_bits *b, const uint32_t *ht,
                      uint32_t off, uint32_t *out_sym);
int capy_br_read_num_types(struct capy_br_bits *b, uint32_t *out_n);
int capy_br_read_ctx_map(struct capy_br_bits *b, struct capy_br_state *s,
                         uint32_t map_size, uint8_t *map, uint32_t *out_trees);

#endif /* CAPY_NET_BROTLI_INTERNAL_H */
