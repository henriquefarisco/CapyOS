/*
 * userland/lib/capylibc-net/capy_brotli_tables.c
 *
 * RFC 7932 static prefix tables and static-dictionary word transform engine.
 * Pure freestanding C11; reads .rodata from third_party/brotli/rfc7932_dict.c.
 */
#include "capy_brotli.h"
#include "rfc7932_dict.h"

const uint8_t capy_br_cl_order[18] = {
  1u, 2u, 3u, 4u, 0u, 5u, 17u, 6u, 16u,
  7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u
};

const uint8_t capy_br_ins_range[9] = { 0u, 0u, 8u, 8u, 0u, 16u, 8u, 16u, 16u };
const uint8_t capy_br_copy_range[9] = { 0u, 8u, 0u, 8u, 16u, 0u, 16u, 8u, 16u };

const struct capy_br_len_code capy_br_ins_codes[24] = {
  {    0u,  0u }, {    1u,  0u }, {    2u,  0u }, {    3u,  0u },
  {    4u,  0u }, {    5u,  0u }, {    6u,  1u }, {    8u,  1u },
  {   10u,  2u }, {   14u,  2u }, {   18u,  3u }, {   26u,  3u },
  {   34u,  4u }, {   50u,  4u }, {   66u,  5u }, {   98u,  5u },
  {  130u,  6u }, {  194u,  7u }, {  322u,  8u }, {  578u,  9u },
  { 1090u, 10u }, { 2114u, 12u }, { 6210u, 14u }, { 22594u, 24u }
};

const struct capy_br_len_code capy_br_copy_codes[24] = {
  {    2u,  0u }, {    3u,  0u }, {    4u,  0u }, {    5u,  0u },
  {    6u,  0u }, {    7u,  0u }, {    8u,  0u }, {    9u,  0u },
  {   10u,  1u }, {   12u,  1u }, {   14u,  2u }, {   18u,  2u },
  {   22u,  3u }, {   30u,  3u }, {   38u,  4u }, {   54u,  4u },
  {   70u,  5u }, {  102u,  5u }, {  134u,  6u }, {  198u,  7u },
  {  326u,  8u }, {  582u,  9u }, { 1094u, 10u }, { 2118u, 24u }
};

const uint8_t capy_br_dist_short_idx[16] = {
  0u, 1u, 2u, 3u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u
};

const int8_t capy_br_dist_short_off[16] = {
  0, 0, 0, 0, -1, 1, -2, 2, -3, 3, -1, 1, -2, 2, -3, 3
};

static size_t br_to_upper_utf8(uint8_t *p, size_t avail) {
  if (avail == 0u) return 0u;
  if (p[0] < 0xc0u) {
    if (p[0] >= 'a' && p[0] <= 'z') p[0] ^= 32u;
    return 1u;
  }
  if (p[0] < 0xe0u) {
    if (avail >= 2u) p[1] ^= 32u;
    return 2u;
  }
  if (avail >= 3u) p[2] ^= 5u;
  return 3u;
}

static int br_append_affix(uint8_t affix_idx, uint8_t *dst, size_t dst_cap,
                           size_t *pos) {
  uint16_t off;
  uint8_t len;
  size_t i;
  if (affix_idx >= 50u) return CAPY_BROTLI_ERR_FORMAT;
  off = rfc7932_prefix_suffix_map[affix_idx];
  if (off >= RFC7932_PREFIX_POOL_SIZE) return CAPY_BROTLI_ERR_FORMAT;
  len = rfc7932_prefix_suffix[off];
  if ((size_t)off + 1u + (size_t)len > RFC7932_PREFIX_POOL_SIZE)
    return CAPY_BROTLI_ERR_FORMAT;
  if (*pos > dst_cap || (size_t)len > dst_cap - *pos)
    return CAPY_BROTLI_ERR_OVERFLOW;
  for (i = 0u; i < (size_t)len; ++i)
    dst[(*pos)++] = rfc7932_prefix_suffix[off + 1u + i];
  return CAPY_BROTLI_OK;
}

int capy_br_dict_transform(uint32_t copy_len, uint32_t word_idx,
                           uint8_t *dst, size_t dst_cap, size_t *out_len) {
  uint8_t nbits;
  uint32_t mask, base_id, tr_id, word_off;
  const struct rfc7932_transform *tr;
  const uint8_t *word;
  uint32_t wlen = copy_len;
  uint32_t skip = 0u;
  size_t pos = 0u, word_start, i;
  int rc;

  if (copy_len < 4u || copy_len > 24u || !dst || !out_len)
    return CAPY_BROTLI_ERR_FORMAT;
  nbits = rfc7932_dict_size_bits[copy_len];
  if (nbits == 0u) return CAPY_BROTLI_ERR_FORMAT;
  mask = (1u << nbits) - 1u;
  base_id = word_idx & mask;
  tr_id = word_idx >> nbits;
  if (tr_id >= RFC7932_NUM_TRANSFORMS) return CAPY_BROTLI_ERR_FORMAT;
  if (base_id > (RFC7932_DICT_SIZE - rfc7932_dict_offsets[copy_len]) / copy_len)
    return CAPY_BROTLI_ERR_FORMAT;
  word_off = rfc7932_dict_offsets[copy_len] + base_id * copy_len;
  if (word_off + copy_len > RFC7932_DICT_SIZE) return CAPY_BROTLI_ERR_FORMAT;
  word = rfc7932_dict_data + word_off;
  tr = &rfc7932_transforms[tr_id];

  rc = br_append_affix(tr->prefix_idx, dst, dst_cap, &pos);
  if (rc != CAPY_BROTLI_OK) return rc;

  if (tr->type >= 1u && tr->type <= 9u) {
    wlen = (wlen > tr->type) ? (wlen - tr->type) : 0u;
  } else if (tr->type >= 12u && tr->type <= 20u) {
    uint32_t omit = (uint32_t)(tr->type - 11u);
    if (omit >= wlen) {
      wlen = 0u;
    } else {
      skip = omit;
      wlen -= omit;
    }
  } else if (tr->type != 0u && tr->type != 10u && tr->type != 11u) {
    return CAPY_BROTLI_ERR_FORMAT;
  }

  if (pos > dst_cap || (size_t)wlen > dst_cap - pos)
    return CAPY_BROTLI_ERR_OVERFLOW;
  word_start = pos;
  for (i = 0u; i < (size_t)wlen; ++i) dst[pos++] = word[skip + i];
  if (tr->type == 10u && wlen > 0u) {
    (void)br_to_upper_utf8(dst + word_start, wlen);
  } else if (tr->type == 11u) {
    i = 0u;
    while (i < (size_t)wlen) {
      size_t step = br_to_upper_utf8(dst + word_start + i, (size_t)wlen - i);
      i += (step > 0u) ? step : 1u;
    }
  }

  rc = br_append_affix(tr->suffix_idx, dst, dst_cap, &pos);
  if (rc != CAPY_BROTLI_OK) return rc;
  *out_len = pos;
  return CAPY_BROTLI_OK;
}
