/*
 * userland/lib/capylibc-net/capy_brotli_huff.c
 *
 * Bit reader and RFC 7932 §3.5 canonical LSB-first Huffman tables + context
 * map / block-type helpers for capy_brotli.c. Pure C11 freestanding.
 */
#include "capy_brotli_internal.h"

int capy_br_bits_read(struct capy_br_bits *b, uint32_t n, uint32_t *out) {
  if (n == 0u) {
    *out = 0u;
    return CAPY_BROTLI_OK;
  }
  while (b->nbits < n && b->pos < b->len) {
    b->acc |= (uint64_t)b->src[b->pos++] << b->nbits;
    b->nbits += 8u;
  }
  if (b->nbits < n) return CAPY_BROTLI_ERR_TRUNC;
  *out = (uint32_t)(b->acc & ((1ULL << n) - 1ULL));
  b->acc >>= n;
  b->nbits -= n;
  return CAPY_BROTLI_OK;
}

uint32_t capy_br_bits_peek(struct capy_br_bits *b, uint32_t n) {
  while (b->nbits <= 56u && b->pos < b->len) {
    b->acc |= (uint64_t)b->src[b->pos++] << b->nbits;
    b->nbits += 8u;
  }
  return (uint32_t)(b->acc & ((1ULL << n) - 1ULL));
}

int capy_br_bits_align_zero(struct capy_br_bits *b) {
  uint32_t rem = b->nbits & 7u;
  if (rem > 0u) {
    uint32_t pad = 0u;
    int rc = capy_br_bits_read(b, rem, &pad);
    if (rc != CAPY_BROTLI_OK) return rc;
    if (pad != 0u) return CAPY_BROTLI_ERR_FORMAT;
  }
  return CAPY_BROTLI_OK;
}

int capy_br_bits_skip_bytes(struct capy_br_bits *b, size_t n) {
  while (n > 0u && b->nbits >= 8u) {
    b->acc >>= 8u;
    b->nbits -= 8u;
    n--;
  }
  if (n > b->len - b->pos) return CAPY_BROTLI_ERR_TRUNC;
  b->pos += n;
  return CAPY_BROTLI_OK;
}

int capy_br_bits_copy_bytes(struct capy_br_bits *b, uint8_t *dst, size_t n) {
  size_t i = 0u;
  while (i < n && b->nbits >= 8u) {
    dst[i++] = (uint8_t)(b->acc & 0xFFu);
    b->acc >>= 8u;
    b->nbits -= 8u;
  }
  if (n - i > b->len - b->pos) return CAPY_BROTLI_ERR_TRUNC;
  for (; i < n; ++i) dst[i] = b->src[b->pos++];
  return CAPY_BROTLI_OK;
}

int capy_br_bits_verify_eof(struct capy_br_bits *b) {
  int rc = capy_br_bits_align_zero(b);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (b->nbits > 0u || b->pos != b->len) return CAPY_BROTLI_ERR_FORMAT;
  return CAPY_BROTLI_OK;
}

static uint32_t br_bit_rev(uint32_t v, uint32_t bits) {
  uint32_t r = 0u, i;
  for (i = 0u; i < bits; ++i) {
    r = (r << 1u) | (v & 1u);
    v >>= 1u;
  }
  return r;
}

static int br_build_table(struct capy_br_state *s, const uint8_t *lens,
                          uint32_t alpha, uint32_t *out_off) {
  uint16_t count[CAPY_BR_MAX_BITS + 1u];
  uint32_t next_code[CAPY_BR_MAX_BITS + 1u];
  uint32_t sub_off[CAPY_BR_ROOT_SIZE];
  uint8_t sub_bits[CAPY_BR_ROOT_SIZE];
  uint32_t base, sym, len, max_len = 0u, used = 0u, total_sub = 0u, i;

  for (i = 0u; i <= CAPY_BR_MAX_BITS; ++i) count[i] = 0u;
  for (sym = 0u; sym < alpha; ++sym) {
    len = lens[sym];
    if (len > CAPY_BR_MAX_BITS) return CAPY_BROTLI_ERR_FORMAT;
    if (len > 0u) {
      count[len]++;
      if (len > max_len) max_len = len;
    }
  }
  if (max_len == 0u) return CAPY_BROTLI_ERR_FORMAT;

  next_code[0] = 0u;
  for (len = 1u; len <= CAPY_BR_MAX_BITS; ++len) {
    used = (used + count[len - 1u]) << 1u;
    next_code[len] = used;
    if (used + count[len] > (1u << len)) return CAPY_BROTLI_ERR_FORMAT;
  }
  if (used + count[CAPY_BR_MAX_BITS] != (1u << CAPY_BR_MAX_BITS)) {
    /* Only a single 1-bit symbol isn't valid here; simple nsym=1 is handled before. */
    return CAPY_BROTLI_ERR_FORMAT;
  }

  if (s->ht_used + CAPY_BR_ROOT_SIZE > CAPY_BR_HT_CAP)
    return CAPY_BROTLI_ERR_MEM;
  base = s->ht_used;
  s->ht_used += CAPY_BR_ROOT_SIZE;
  *out_off = base;

  for (i = 0u; i < CAPY_BR_ROOT_SIZE; ++i) {
    s->ht[base + i] = 0u;
    sub_off[i] = 0u;
    sub_bits[i] = 0u;
  }

  /* Pass 1: determine subtable sizes for codes longer than ROOT_BITS. */
  if (max_len > CAPY_BR_ROOT_BITS) {
    uint32_t tmp_code[CAPY_BR_MAX_BITS + 1u];
    for (i = 0u; i <= CAPY_BR_MAX_BITS; ++i) tmp_code[i] = next_code[i];
    for (sym = 0u; sym < alpha; ++sym) {
      len = lens[sym];
      if (len <= CAPY_BR_ROOT_BITS) continue;
      uint32_t rev = br_bit_rev(tmp_code[len]++, len);
      uint32_t idx = rev & (CAPY_BR_ROOT_SIZE - 1u);
      uint8_t sb = (uint8_t)(len - CAPY_BR_ROOT_BITS);
      if (sb > sub_bits[idx]) sub_bits[idx] = sb;
    }
    for (i = 0u; i < CAPY_BR_ROOT_SIZE; ++i) {
      if (sub_bits[i] > 0u) {
        uint32_t sz = 1u << sub_bits[i];
        if (s->ht_used + sz > CAPY_BR_HT_CAP) return CAPY_BROTLI_ERR_MEM;
        sub_off[i] = s->ht_used;
        s->ht_used += sz;
        total_sub += sz;
        s->ht[base + i] = 0x80000000u | ((uint32_t)sub_bits[i] << 24u) |
                          (sub_off[i] & 0x00FFFFFFu);
      }
    }
  }
  (void)total_sub;

  /* Pass 2: populate root and secondary lookup slots. */
  for (sym = 0u; sym < alpha; ++sym) {
    len = lens[sym];
    if (len == 0u) continue;
    uint32_t rev = br_bit_rev(next_code[len]++, len);
    if (len <= CAPY_BR_ROOT_BITS) {
      uint32_t step = 1u << len;
      uint32_t val = (len << 16u) | sym;
      for (i = rev; i < CAPY_BR_ROOT_SIZE; i += step) s->ht[base + i] = val;
    } else {
      uint32_t ridx = rev & (CAPY_BR_ROOT_SIZE - 1u);
      uint32_t sb = sub_bits[ridx];
      uint32_t ssz = 1u << sb;
      uint32_t slen = len - CAPY_BR_ROOT_BITS;
      uint32_t step = 1u << slen;
      uint32_t srev = rev >> CAPY_BR_ROOT_BITS;
      uint32_t val = (slen << 16u) | sym;
      for (i = srev; i < ssz; i += step) s->ht[sub_off[ridx] + i] = val;
    }
  }
  return CAPY_BROTLI_OK;
}

static uint32_t br_alpha_bits(uint32_t alpha) {
  uint32_t b = 0u;
  uint32_t v = (alpha > 1u) ? (alpha - 1u) : 0u;
  while (v > 0u) {
    b++;
    v >>= 1u;
  }
  return b;
}

static int br_read_simple_tree(struct capy_br_bits *b, struct capy_br_state *s,
                               uint32_t alpha, uint32_t *out_off) {
  uint32_t nsym = 0u, abits = br_alpha_bits(alpha), syms[4], i, j;
  int rc = capy_br_bits_read(b, 2u, &nsym);
  if (rc != CAPY_BROTLI_OK) return rc;
  nsym += 1u;
  for (i = 0u; i < nsym; ++i) {
    rc = capy_br_bits_read(b, abits, &syms[i]);
    if (rc != CAPY_BROTLI_OK) return rc;
    if (syms[i] >= alpha) return CAPY_BROTLI_ERR_FORMAT;
    for (j = 0u; j < i; ++j) {
      if (syms[j] == syms[i]) return CAPY_BROTLI_ERR_FORMAT;
    }
  }
  if (nsym == 1u) {
    uint32_t base;
    if (s->ht_used + CAPY_BR_ROOT_SIZE > CAPY_BR_HT_CAP)
      return CAPY_BROTLI_ERR_MEM;
    base = s->ht_used;
    s->ht_used += CAPY_BR_ROOT_SIZE;
    for (i = 0u; i < CAPY_BR_ROOT_SIZE; ++i) s->ht[base + i] = syms[0];
    *out_off = base;
    return CAPY_BROTLI_OK;
  }
  for (i = 0u; i < alpha; ++i) s->tmp_lens[i] = 0u;
  if (nsym == 2u) {
    s->tmp_lens[syms[0]] = 1u;
    s->tmp_lens[syms[1]] = 1u;
  } else if (nsym == 3u) {
    s->tmp_lens[syms[0]] = 1u;
    s->tmp_lens[syms[1]] = 2u;
    s->tmp_lens[syms[2]] = 2u;
  } else {
    uint32_t tsel = 0u;
    rc = capy_br_bits_read(b, 1u, &tsel);
    if (rc != CAPY_BROTLI_OK) return rc;
    if (tsel == 0u) {
      for (i = 0u; i < 4u; ++i) s->tmp_lens[syms[i]] = 2u;
    } else {
      s->tmp_lens[syms[0]] = 1u;
      s->tmp_lens[syms[1]] = 2u;
      s->tmp_lens[syms[2]] = 3u;
      s->tmp_lens[syms[3]] = 3u;
    }
  }
  return br_build_table(s, s->tmp_lens, alpha, out_off);
}

static int br_read_cl_sym(struct capy_br_bits *b, uint32_t *out_len) {
  uint32_t p = capy_br_bits_peek(b, 4u);
  uint32_t l = 0u, bits = 0u;
  if ((p & 3u) == 0u) { l = 0u; bits = 2u; }
  else if ((p & 3u) == 1u) { l = 4u; bits = 2u; }
  else if ((p & 3u) == 2u) { l = 3u; bits = 2u; }
  else if ((p & 7u) == 3u) { l = 2u; bits = 3u; }
  else if ((p & 15u) == 7u) { l = 1u; bits = 4u; }
  else { l = 5u; bits = 4u; }
  if (b->nbits < bits) return CAPY_BROTLI_ERR_TRUNC;
  b->acc >>= bits;
  b->nbits -= bits;
  *out_len = l;
  return CAPY_BROTLI_OK;
}

static int br_read_cl_table(struct capy_br_bits *b, uint32_t hskip,
                            uint8_t cl_lens[18], uint16_t cl_sym[32],
                            uint8_t cl_bits[32]) {
  uint32_t i, space = 32u, num_codes = 0u, last_sym = 0u;
  uint16_t count[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
  uint32_t next_code[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
  uint32_t used = 0u;
  for (i = 0u; i < 18u; ++i) cl_lens[i] = 0u;
  for (i = hskip; i < 18u && space > 0u; ++i) {
    uint32_t l = 0u, sym = capy_br_cl_order[i];
    int rc = br_read_cl_sym(b, &l);
    if (rc != CAPY_BROTLI_OK) return rc;
    cl_lens[sym] = (uint8_t)l;
    if (l != 0u) {
      if ((32u >> l) > space) return CAPY_BROTLI_ERR_FORMAT;
      space -= (32u >> l);
      count[l]++;
      num_codes++;
      last_sym = sym;
    }
  }
  if (num_codes == 0u || (num_codes > 1u && space != 0u))
    return CAPY_BROTLI_ERR_FORMAT;
  if (num_codes == 1u) {
    for (i = 0u; i < 32u; ++i) {
      cl_sym[i] = (uint16_t)last_sym;
      cl_bits[i] = 0u;
    }
    return CAPY_BROTLI_OK;
  }
  for (i = 1u; i <= 5u; ++i) {
    used = (used + count[i - 1u]) << 1u;
    next_code[i] = used;
  }
  for (i = 0u; i < 18u; ++i) {
    uint32_t l = cl_lens[i];
    if (l == 0u) continue;
    uint32_t rev = br_bit_rev(next_code[l]++, l);
    uint32_t step = 1u << l;
    for (uint32_t j = rev; j < 32u; j += step) {
      cl_sym[j] = (uint16_t)i;
      cl_bits[j] = (uint8_t)l;
    }
  }
  return CAPY_BROTLI_OK;
}

int capy_br_read_tree(struct capy_br_bits *b, struct capy_br_state *s,
                      uint32_t alpha, uint32_t *out_off) {
  uint32_t hskip = 0u, sym = 0u, prev_len = 8u, space = 32768u;
  uint32_t repeat = 0u, repeat_len = 0u, i;
  uint8_t cl_lens[18], cl_bits[32];
  uint16_t cl_sym[32];
  int rc;
  if (alpha == 0u || alpha > CAPY_BR_MAX_ALPHA) return CAPY_BROTLI_ERR_FORMAT;
  rc = capy_br_bits_read(b, 2u, &hskip);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (hskip == 1u) return br_read_simple_tree(b, s, alpha, out_off);
  rc = br_read_cl_table(b, hskip, cl_lens, cl_sym, cl_bits);
  if (rc != CAPY_BROTLI_OK) return rc;
  for (i = 0u; i < alpha; ++i) s->tmp_lens[i] = 0u;

  while (sym < alpha && space > 0u) {
    uint32_t p = capy_br_bits_peek(b, 5u);
    uint32_t csym = cl_sym[p];
    uint32_t cb = cl_bits[p];
    if (b->nbits < cb) return CAPY_BROTLI_ERR_TRUNC;
    b->acc >>= cb;
    b->nbits -= cb;
    if (csym < 16u) {
      repeat = 0u;
      s->tmp_lens[sym++] = (uint8_t)csym;
      if (csym != 0u) {
        prev_len = csym;
        if (space < (32768u >> csym)) return CAPY_BROTLI_ERR_FORMAT;
        space -= (32768u >> csym);
      }
    } else {
      uint32_t extra_bits = (csym == 16u) ? 2u : 3u;
      uint32_t new_len = (csym == 16u) ? prev_len : 0u;
      uint32_t extra = 0u, old_r, delta;
      rc = capy_br_bits_read(b, extra_bits, &extra);
      if (rc != CAPY_BROTLI_OK) return rc;
      if (repeat_len != new_len) {
        repeat = 0u;
        repeat_len = new_len;
      }
      old_r = repeat;
      if (repeat > 0u) repeat = (repeat - 2u) << extra_bits;
      repeat += extra + 3u;
      delta = repeat - old_r;
      if (delta > alpha - sym) return CAPY_BROTLI_ERR_FORMAT;
      if (repeat_len != 0u) {
        uint32_t cost = delta * (32768u >> repeat_len);
        if (space < cost) return CAPY_BROTLI_ERR_FORMAT;
        space -= cost;
      }
      for (i = 0u; i < delta; ++i) s->tmp_lens[sym++] = (uint8_t)repeat_len;
    }
  }
  if (space != 0u) return CAPY_BROTLI_ERR_FORMAT;
  return br_build_table(s, s->tmp_lens, alpha, out_off);
}

int capy_br_huff_read(struct capy_br_bits *b, const uint32_t *ht,
                      uint32_t off, uint32_t *out_sym) {
  uint32_t p = capy_br_bits_peek(b, CAPY_BR_ROOT_BITS);
  uint32_t e = ht[off + p];
  if ((e & 0x80000000u) != 0u) {
    uint32_t sbits = (e >> 24u) & 0x7Fu;
    uint32_t soff = e & 0x00FFFFFFu;
    uint32_t sp, len;
    if (b->nbits < CAPY_BR_ROOT_BITS) return CAPY_BROTLI_ERR_TRUNC;
    b->acc >>= CAPY_BR_ROOT_BITS;
    b->nbits -= CAPY_BR_ROOT_BITS;
    sp = capy_br_bits_peek(b, sbits);
    e = ht[soff + sp];
    len = (e >> 16u) & 0xFFu;
    if (b->nbits < len) return CAPY_BROTLI_ERR_TRUNC;
    b->acc >>= len;
    b->nbits -= len;
    *out_sym = e & 0xFFFFu;
    return CAPY_BROTLI_OK;
  }
  {
    uint32_t len = (e >> 16u) & 0xFFu;
    if (b->nbits < len) return CAPY_BROTLI_ERR_TRUNC;
    b->acc >>= len;
    b->nbits -= len;
    *out_sym = e & 0xFFFFu;
    return CAPY_BROTLI_OK;
  }
}

int capy_br_read_num_types(struct capy_br_bits *b, uint32_t *out_n) {
  uint32_t flag = 0u, v = 0u, extra = 0u;
  int rc = capy_br_bits_read(b, 1u, &flag);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (flag == 0u) { *out_n = 1u; return CAPY_BROTLI_OK; }
  rc = capy_br_bits_read(b, 3u, &v);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (v == 0u) { *out_n = 2u; return CAPY_BROTLI_OK; }
  rc = capy_br_bits_read(b, v, &extra);
  if (rc != CAPY_BROTLI_OK) return rc;
  *out_n = (1u << v) + 1u + extra;
  return CAPY_BROTLI_OK;
}

int capy_br_read_ctx_map(struct capy_br_bits *b, struct capy_br_state *s,
                         uint32_t map_size, uint8_t *map, uint32_t *out_trees) {
  uint32_t ntrees = 0u, i, use_rle = 0u, max_rle = 0u, tree_off = 0u, use_mtf = 0u;
  int rc = capy_br_read_num_types(b, &ntrees);
  if (rc != CAPY_BROTLI_OK) return rc;
  *out_trees = ntrees;
  if (ntrees == 1u) {
    for (i = 0u; i < map_size; ++i) map[i] = 0u;
    return CAPY_BROTLI_OK;
  }
  rc = capy_br_bits_read(b, 1u, &use_rle);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (use_rle) {
    rc = capy_br_bits_read(b, 4u, &max_rle);
    if (rc != CAPY_BROTLI_OK) return rc;
    max_rle += 1u;
  }
  rc = capy_br_read_tree(b, s, ntrees + max_rle, &tree_off);
  if (rc != CAPY_BROTLI_OK) return rc;
  i = 0u;
  while (i < map_size) {
    uint32_t sym = 0u;
    rc = capy_br_huff_read(b, s->ht, tree_off, &sym);
    if (rc != CAPY_BROTLI_OK) return rc;
    if (sym == 0u) {
      map[i++] = 0u;
    } else if (sym <= max_rle) {
      uint32_t extra = 0u, run;
      rc = capy_br_bits_read(b, sym, &extra);
      if (rc != CAPY_BROTLI_OK) return rc;
      run = (1u << sym) + extra;
      if (run > map_size - i) return CAPY_BROTLI_ERR_FORMAT;
      while (run-- > 0u) map[i++] = 0u;
    } else {
      map[i++] = (uint8_t)(sym - max_rle);
    }
  }
  rc = capy_br_bits_read(b, 1u, &use_mtf);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (use_mtf) {
    uint8_t mtf[256];
    for (i = 0u; i < 256u; ++i) mtf[i] = (uint8_t)i;
    for (i = 0u; i < map_size; ++i) {
      uint8_t idx = map[i], val = mtf[idx];
      uint32_t j;
      map[i] = val;
      for (j = idx; j > 0u; --j) mtf[j] = mtf[j - 1u];
      mtf[0] = val;
    }
  }
  return CAPY_BROTLI_OK;
}
