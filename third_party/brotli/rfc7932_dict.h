/*
 * third_party/brotli/rfc7932_dict.h
 *
 * RFC 7932 static dictionary and 121 word transforms (MIT License; see LICENSE).
 * Pure .rodata tables extracted verbatim from MIT-licensed libbrotlicommon 1.2.0.
 */
#ifndef CAPY_THIRD_PARTY_RFC7932_DICT_H
#define CAPY_THIRD_PARTY_RFC7932_DICT_H

#include <stdint.h>

#define RFC7932_DICT_SIZE        122784u
#define RFC7932_NUM_TRANSFORMS   121u
#define RFC7932_PREFIX_POOL_SIZE 217u

struct rfc7932_transform {
  uint8_t prefix_idx;
  uint8_t type;
  uint8_t suffix_idx;
};

struct rfc7932_prefix_range {
  uint16_t offset;
  uint8_t nbits;
};

extern const uint8_t rfc7932_dict_size_bits[32];
extern const uint32_t rfc7932_dict_offsets[32];
extern const uint8_t rfc7932_dict_data[RFC7932_DICT_SIZE];
extern const uint8_t rfc7932_prefix_suffix[RFC7932_PREFIX_POOL_SIZE];
extern const uint16_t rfc7932_prefix_suffix_map[50];
extern const struct rfc7932_transform rfc7932_transforms[RFC7932_NUM_TRANSFORMS];
extern const struct rfc7932_prefix_range rfc7932_block_len_ranges[26];
extern const uint8_t rfc7932_context_lookup[2048];

#endif /* CAPY_THIRD_PARTY_RFC7932_DICT_H */
