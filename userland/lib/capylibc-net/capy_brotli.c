/*
 * userland/lib/capylibc-net/capy_brotli.c
 *
 * Pure C11 freestanding RFC 7932 Brotli decompressor for CapyOS.
 * Handles WBITS 10..24, uncompressed/metadata/compressed meta-blocks,
 * block-type switching, context modeling (LSB6/MSB6/UTF8/Signed),
 * RLE/MTF context maps, sliding-window backreferences, and RFC 7932 static
 * dictionary + all 121 word transforms. Fail-closed on corrupt/truncated data.
 */
#include "capy_brotli_internal.h"
#include "rfc7932_dict.h"

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdlib.h>
#define BR_HOST_BUILD 1
#else
#include "capylibc/capylibc.h"
#define BR_HOST_BUILD 0
#endif

static struct capy_br_state *g_br_state;

static struct capy_br_state *br_ensure_state(void) {
  if (g_br_state) return g_br_state;
#if BR_HOST_BUILD
  g_br_state = (struct capy_br_state *)calloc(1u, sizeof(*g_br_state));
#else
  void *p = capy_mmap(NULL, sizeof(*g_br_state),
                      CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
  if (p && p != (void *)-1) g_br_state = (struct capy_br_state *)p;
#endif
  return g_br_state;
}

struct br_block_cat {
  uint32_t ntypes;
  uint32_t cur;
  uint32_t prev;
  uint32_t rem;
  uint32_t type_tree;
  uint32_t len_tree;
};

static int br_read_wbits(struct capy_br_bits *b, uint32_t *out_wbits) {
  uint32_t v = 0u;
  int rc = capy_br_bits_read(b, 1u, &v);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (v == 0u) { *out_wbits = 16u; return CAPY_BROTLI_OK; }
  rc = capy_br_bits_read(b, 3u, &v);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (v != 0u) { *out_wbits = 17u + v; return CAPY_BROTLI_OK; }
  rc = capy_br_bits_read(b, 3u, &v);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (v == 1u) return CAPY_BROTLI_ERR_FORMAT; /* reserved / large window */
  *out_wbits = (v == 0u) ? 17u : (8u + v);
  return CAPY_BROTLI_OK;
}

static int br_read_block_len(struct capy_br_bits *b,
                             const struct capy_br_state *s,
                             uint32_t tree_off, uint32_t *out_len) {
  uint32_t sym = 0u, extra = 0u;
  int rc = capy_br_huff_read(b, s->ht, tree_off, &sym);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (sym >= 26u) return CAPY_BROTLI_ERR_FORMAT;
  rc = capy_br_bits_read(b, rfc7932_block_len_ranges[sym].nbits, &extra);
  if (rc != CAPY_BROTLI_OK) return rc;
  *out_len = (uint32_t)rfc7932_block_len_ranges[sym].offset + extra;
  return CAPY_BROTLI_OK;
}

static int br_init_cat(struct capy_br_bits *b, struct capy_br_state *s,
                       struct br_block_cat *cat) {
  int rc = capy_br_read_num_types(b, &cat->ntypes);
  if (rc != CAPY_BROTLI_OK) return rc;
  cat->cur = 0u;
  cat->prev = 1u;
  cat->rem = 0x7FFFFFFFu;
  cat->type_tree = 0u;
  cat->len_tree = 0u;
  if (cat->ntypes >= 2u) {
    rc = capy_br_read_tree(b, s, cat->ntypes + 2u, &cat->type_tree);
    if (rc != CAPY_BROTLI_OK) return rc;
    rc = capy_br_read_tree(b, s, 26u, &cat->len_tree);
    if (rc != CAPY_BROTLI_OK) return rc;
    rc = br_read_block_len(b, s, cat->len_tree, &cat->rem);
    if (rc != CAPY_BROTLI_OK) return rc;
  }
  return CAPY_BROTLI_OK;
}

static int br_step_cat(struct capy_br_bits *b, const struct capy_br_state *s,
                       struct br_block_cat *cat) {
  uint32_t sym = 0u, next_t;
  int rc;
  if (cat->ntypes < 2u || cat->rem > 0u) return CAPY_BROTLI_OK;
  rc = capy_br_huff_read(b, s->ht, cat->type_tree, &sym);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (sym == 0u) next_t = cat->prev;
  else if (sym == 1u) {
    next_t = cat->cur + 1u;
    if (next_t == cat->ntypes) next_t = 0u;
  } else {
    next_t = sym - 2u;
    if (next_t >= cat->ntypes) return CAPY_BROTLI_ERR_FORMAT;
  }
  cat->prev = cat->cur;
  cat->cur = next_t;
  return br_read_block_len(b, s, cat->len_tree, &cat->rem);
}

static int br_read_meta_hdr(struct capy_br_bits *b, uint32_t *is_last,
                            uint32_t *is_empty, uint32_t *is_uncomp,
                            uint32_t *is_meta, uint32_t *out_len) {
  uint32_t mn = 0u, i, val = 0u;
  int rc;
  *is_empty = 0u;
  *is_uncomp = 0u;
  *is_meta = 0u;
  *out_len = 0u;
  rc = capy_br_bits_read(b, 1u, is_last);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (*is_last) {
    rc = capy_br_bits_read(b, 1u, is_empty);
    if (rc != CAPY_BROTLI_OK || *is_empty) return rc;
  }
  rc = capy_br_bits_read(b, 2u, &mn);
  if (rc != CAPY_BROTLI_OK) return rc;
  if (mn == 3u) {
    uint32_t rsv = 0u, mslen = 0u;
    if (*is_last) return CAPY_BROTLI_ERR_FORMAT;
    *is_meta = 1u;
    rc = capy_br_bits_read(b, 1u, &rsv);
    if (rc != CAPY_BROTLI_OK) return rc;
    if (rsv != 0u) return CAPY_BROTLI_ERR_FORMAT;
    rc = capy_br_bits_read(b, 2u, &mslen);
    if (rc != CAPY_BROTLI_OK) return rc;
    if (mslen == 0u) return CAPY_BROTLI_OK;
    for (i = 0u; i < mslen; ++i) {
      uint32_t byte = 0u;
      rc = capy_br_bits_read(b, 8u, &byte);
      if (rc != CAPY_BROTLI_OK) return rc;
      val |= byte << (i * 8u);
    }
    if (mslen > 1u && (val >> ((mslen - 1u) * 8u)) == 0u)
      return CAPY_BROTLI_ERR_FORMAT;
    *out_len = val + 1u;
    return CAPY_BROTLI_OK;
  }
  {
    uint32_t nibbles = 4u + mn;
    for (i = 0u; i < nibbles; ++i) {
      uint32_t nib = 0u;
      rc = capy_br_bits_read(b, 4u, &nib);
      if (rc != CAPY_BROTLI_OK) return rc;
      val |= nib << (i * 4u);
    }
    if (nibbles > 4u && (val >> ((nibbles - 1u) * 4u)) == 0u)
      return CAPY_BROTLI_ERR_FORMAT;
    *out_len = val + 1u;
  }
  if (!*is_last) {
    rc = capy_br_bits_read(b, 1u, is_uncomp);
    if (rc != CAPY_BROTLI_OK) return rc;
  }
  return CAPY_BROTLI_OK;
}

static int br_decode_compressed(struct capy_br_bits *b, struct capy_br_state *s,
                                uint32_t mlen, uint32_t max_win,
                                uint32_t dist_rb[4],
                                uint8_t *dst, size_t dst_cap, size_t *pos) {
  struct br_block_cat lc, ic, dc;
  uint32_t npostfix = 0u, ndirect = 0u, dalpha, ntrees_l = 0u, ntrees_d = 0u, i;
  size_t mrem = mlen;
  int rc;

  s->ht_used = 0u;
  rc = br_init_cat(b, s, &lc); if (rc != CAPY_BROTLI_OK) return rc;
  rc = br_init_cat(b, s, &ic); if (rc != CAPY_BROTLI_OK) return rc;
  rc = br_init_cat(b, s, &dc); if (rc != CAPY_BROTLI_OK) return rc;

  rc = capy_br_bits_read(b, 2u, &npostfix); if (rc != CAPY_BROTLI_OK) return rc;
  rc = capy_br_bits_read(b, 4u, &ndirect); if (rc != CAPY_BROTLI_OK) return rc;
  ndirect <<= npostfix;
  dalpha = 16u + ndirect + (48u << npostfix);

  for (i = 0u; i < lc.ntypes; ++i) {
    uint32_t mode = 0u;
    rc = capy_br_bits_read(b, 2u, &mode);
    if (rc != CAPY_BROTLI_OK) return rc;
    s->ctx_modes[i] = (uint8_t)mode;
  }
  rc = capy_br_read_ctx_map(b, s, lc.ntypes * 64u, s->lit_cmap, &ntrees_l);
  if (rc != CAPY_BROTLI_OK) return rc;
  rc = capy_br_read_ctx_map(b, s, dc.ntypes * 4u, s->dist_cmap, &ntrees_d);
  if (rc != CAPY_BROTLI_OK) return rc;

  for (i = 0u; i < ntrees_l; ++i) {
    rc = capy_br_read_tree(b, s, 256u, &s->lit_trees[i]);
    if (rc != CAPY_BROTLI_OK) return rc;
  }
  for (i = 0u; i < ic.ntypes; ++i) {
    rc = capy_br_read_tree(b, s, 704u, &s->cmd_trees[i]);
    if (rc != CAPY_BROTLI_OK) return rc;
  }
  for (i = 0u; i < ntrees_d; ++i) {
    rc = capy_br_read_tree(b, s, dalpha, &s->dist_trees[i]);
    if (rc != CAPY_BROTLI_OK) return rc;
  }

  while (mrem > 0u) {
    uint32_t cmd = 0u, ridx, use_d0, ins_code, copy_code;
    uint32_t ins_len, copy_len, extra = 0u;
    rc = br_step_cat(b, s, &ic);
    if (rc != CAPY_BROTLI_OK) return rc;
    rc = capy_br_huff_read(b, s->ht, s->cmd_trees[ic.cur], &cmd);
    if (rc != CAPY_BROTLI_OK) return rc;
    if (ic.ntypes >= 2u) ic.rem--;

    ridx = cmd >> 6u;
    if (ridx >= 2u) { ridx -= 2u; use_d0 = 0u; }
    else { use_d0 = 1u; }
    if (ridx >= 9u) return CAPY_BROTLI_ERR_FORMAT;
    ins_code = (uint32_t)capy_br_ins_range[ridx] + ((cmd >> 3u) & 7u);
    copy_code = (uint32_t)capy_br_copy_range[ridx] + (cmd & 7u);
    rc = capy_br_bits_read(b, capy_br_ins_codes[ins_code].extra, &extra);
    if (rc != CAPY_BROTLI_OK) return rc;
    ins_len = (uint32_t)capy_br_ins_codes[ins_code].base + extra;
    rc = capy_br_bits_read(b, capy_br_copy_codes[copy_code].extra, &extra);
    if (rc != CAPY_BROTLI_OK) return rc;
    copy_len = (uint32_t)capy_br_copy_codes[copy_code].base + extra;

    if (ins_len > mrem) return CAPY_BROTLI_ERR_FORMAT;
    if ((size_t)ins_len > dst_cap - *pos) return CAPY_BROTLI_ERR_OVERFLOW;
    for (i = 0u; i < ins_len; ++i) {
      uint8_t p1, p2, cid, tid;
      const uint8_t *lut;
      uint32_t sym = 0u;
      rc = br_step_cat(b, s, &lc);
      if (rc != CAPY_BROTLI_OK) return rc;
      p1 = (*pos > 0u) ? dst[*pos - 1u] : 0u;
      p2 = (*pos > 1u) ? dst[*pos - 2u] : 0u;
      lut = rfc7932_context_lookup + ((uint32_t)s->ctx_modes[lc.cur] << 9u);
      cid = (uint8_t)(lut[p1] | lut[256u + p2]);
      tid = s->lit_cmap[(lc.cur << 6u) + cid];
      rc = capy_br_huff_read(b, s->ht, s->lit_trees[tid], &sym);
      if (rc != CAPY_BROTLI_OK) return rc;
      dst[(*pos)++] = (uint8_t)sym;
      if (lc.ntypes >= 2u) lc.rem--;
    }
    mrem -= ins_len;
    if (mrem == 0u) break;

    {
      uint32_t dcode = 0u, dist = 0u;
      uint32_t max_dist = (*pos < (size_t)max_win) ? (uint32_t)*pos : max_win;
      if (use_d0) {
        dist = dist_rb[0];
      } else {
        uint32_t dctx = (copy_len > 4u) ? 3u : (copy_len - 2u);
        uint8_t dtid;
        rc = br_step_cat(b, s, &dc);
        if (rc != CAPY_BROTLI_OK) return rc;
        dtid = s->dist_cmap[(dc.cur << 2u) + dctx];
        rc = capy_br_huff_read(b, s->ht, s->dist_trees[dtid], &dcode);
        if (rc != CAPY_BROTLI_OK) return rc;
        if (dc.ntypes >= 2u) dc.rem--;
        if (dcode < 16u) {
          int32_t d = (int32_t)dist_rb[capy_br_dist_short_idx[dcode]] +
                      (int32_t)capy_br_dist_short_off[dcode];
          if (d <= 0) return CAPY_BROTLI_ERR_FORMAT;
          dist = (uint32_t)d;
        } else {
          uint32_t x = dcode - 16u;
          if (x < ndirect) {
            dist = x + 1u;
          } else {
            uint32_t pmask = (1u << npostfix) - 1u;
            uint32_t postfix, nbits, off, dex = 0u;
            uint64_t big_d;
            x -= ndirect;
            postfix = x & pmask;
            x >>= npostfix;
            nbits = 1u + (x >> 1u);
            if (nbits > 24u) return CAPY_BROTLI_ERR_FORMAT;
            off = ((2u + (x & 1u)) << nbits) - 4u;
            rc = capy_br_bits_read(b, nbits, &dex);
            if (rc != CAPY_BROTLI_OK) return rc;
            big_d = (((uint64_t)(off + dex)) << npostfix) +
                    (uint64_t)postfix + (uint64_t)ndirect + 1u;
            if (big_d == 0u || big_d > 0x7FFFFFFFu)
              return CAPY_BROTLI_ERR_FORMAT;
            dist = (uint32_t)big_d;
          }
        }
      }
      if (dist == 0u) return CAPY_BROTLI_ERR_FORMAT;
      if (dist > max_dist) {
        size_t wout = 0u;
        uint32_t word_idx = dist - max_dist - 1u;
        rc = capy_br_dict_transform(copy_len, word_idx, dst + *pos,
                                    dst_cap - *pos, &wout);
        if (rc != CAPY_BROTLI_OK) return rc;
        if (wout > mrem) return CAPY_BROTLI_ERR_FORMAT;
        *pos += wout;
        mrem -= wout;
      } else {
        if (!use_d0 && dcode != 0u) {
          dist_rb[3] = dist_rb[2];
          dist_rb[2] = dist_rb[1];
          dist_rb[1] = dist_rb[0];
          dist_rb[0] = dist;
        }
        if (copy_len > mrem) return CAPY_BROTLI_ERR_FORMAT;
        if ((size_t)copy_len > dst_cap - *pos) return CAPY_BROTLI_ERR_OVERFLOW;
        for (i = 0u; i < copy_len; ++i) {
          dst[*pos] = dst[*pos - dist];
          (*pos)++;
        }
        mrem -= copy_len;
      }
    }
  }
  return CAPY_BROTLI_OK;
}

int capy_brotli_decompress(const uint8_t *src, size_t src_len,
                           uint8_t *dst, size_t dst_cap,
                           size_t *out_len) {
  struct capy_br_bits bits;
  struct capy_br_state *s;
  uint32_t wbits = 0u, max_win, dist_rb[4] = { 4u, 11u, 15u, 16u };
  size_t pos = 0u;
  int rc;

  if (!src || src_len == 0u || (!dst && dst_cap > 0u) || !out_len)
    return CAPY_BROTLI_ERR_INVAL;
  *out_len = 0u;
  s = br_ensure_state();
  if (!s) return CAPY_BROTLI_ERR_MEM;

  bits.src = src;
  bits.len = src_len;
  bits.pos = 0u;
  bits.acc = 0u;
  bits.nbits = 0u;

  rc = br_read_wbits(&bits, &wbits);
  if (rc != CAPY_BROTLI_OK) return rc;
  max_win = (1u << wbits) - 16u;

  for (;;) {
    uint32_t is_last = 0u, is_empty = 0u, is_uncomp = 0u, is_meta = 0u, mlen = 0u;
    rc = br_read_meta_hdr(&bits, &is_last, &is_empty, &is_uncomp, &is_meta, &mlen);
    if (rc != CAPY_BROTLI_OK) return rc;
    if (is_empty) break;
    if (is_meta) {
      rc = capy_br_bits_align_zero(&bits);
      if (rc != CAPY_BROTLI_OK) return rc;
      rc = capy_br_bits_skip_bytes(&bits, mlen);
      if (rc != CAPY_BROTLI_OK) return rc;
      continue;
    }
    if (is_uncomp) {
      rc = capy_br_bits_align_zero(&bits);
      if (rc != CAPY_BROTLI_OK) return rc;
      if ((size_t)mlen > dst_cap - pos) return CAPY_BROTLI_ERR_OVERFLOW;
      rc = capy_br_bits_copy_bytes(&bits, dst + pos, mlen);
      if (rc != CAPY_BROTLI_OK) return rc;
      pos += mlen;
    } else {
      rc = br_decode_compressed(&bits, s, mlen, max_win, dist_rb,
                                dst, dst_cap, &pos);
      if (rc != CAPY_BROTLI_OK) return rc;
    }
    if (is_last) break;
  }
  rc = capy_br_bits_verify_eof(&bits);
  if (rc != CAPY_BROTLI_OK) return rc;
  *out_len = pos;
  return CAPY_BROTLI_OK;
}
