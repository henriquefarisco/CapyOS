#include "capylang/capylang_vm.h"

#include <stddef.h>
#include <stdint.h>

#define B3_CHUNK_LEN 1024u
#define B3_BLOCK_LEN 64u
#define B3_CHUNK_START (1u << 0)
#define B3_CHUNK_END (1u << 1)
#define B3_PARENT (1u << 2)
#define B3_ROOT (1u << 3)

static const uint32_t B3_IV[8] = {
    0x6A09E667u, 0xBB67AE85u, 0x3C6EF372u, 0xA54FF53Au,
    0x510E527Fu, 0x9B05688Cu, 0x1F83D9ABu, 0x5BE0CD19u,
};

static const uint8_t B3_MSG_PERM[16] = {
    2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8,
};

static uint32_t rotr32(uint32_t x, uint32_t n) {
  return (x >> n) | (x << (32u - n));
}

static uint32_t load_le32(const uint8_t *p) {
  return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void store_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu);
  p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void g_mix(uint32_t state[16], size_t a, size_t b, size_t c, size_t d,
                  uint32_t mx, uint32_t my) {
  state[a] = state[a] + state[b] + mx;
  state[d] = rotr32(state[d] ^ state[a], 16u);
  state[c] = state[c] + state[d];
  state[b] = rotr32(state[b] ^ state[c], 12u);
  state[a] = state[a] + state[b] + my;
  state[d] = rotr32(state[d] ^ state[a], 8u);
  state[c] = state[c] + state[d];
  state[b] = rotr32(state[b] ^ state[c], 7u);
}

static void compress_block(const uint32_t cv[8], const uint8_t block[64],
                           uint32_t block_len, uint64_t counter, uint32_t flags,
                           uint32_t out_words[16]) {
  uint32_t m[16];
  uint32_t s[16];
  size_t i, round;

  for (i = 0u; i < 16u; ++i) m[i] = load_le32(block + i * 4u);
  for (i = 0u; i < 8u; ++i) s[i] = cv[i];
  s[8] = B3_IV[0];
  s[9] = B3_IV[1];
  s[10] = B3_IV[2];
  s[11] = B3_IV[3];
  s[12] = (uint32_t)(counter & 0xFFFFFFFFu);
  s[13] = (uint32_t)(counter >> 32);
  s[14] = block_len;
  s[15] = flags;

  for (round = 0u; round < 7u; ++round) {
    g_mix(s, 0, 4, 8, 12, m[0], m[1]);
    g_mix(s, 1, 5, 9, 13, m[2], m[3]);
    g_mix(s, 2, 6, 10, 14, m[4], m[5]);
    g_mix(s, 3, 7, 11, 15, m[6], m[7]);
    g_mix(s, 0, 5, 10, 15, m[8], m[9]);
    g_mix(s, 1, 6, 11, 12, m[10], m[11]);
    g_mix(s, 2, 7, 8, 13, m[12], m[13]);
    g_mix(s, 3, 4, 9, 14, m[14], m[15]);
    if (round < 6u) {
      uint32_t perm[16];
      for (i = 0u; i < 16u; ++i) perm[i] = m[B3_MSG_PERM[i]];
      for (i = 0u; i < 16u; ++i) m[i] = perm[i];
    }
  }
  for (i = 0u; i < 8u; ++i) {
    out_words[i] = s[i] ^ s[i + 8u];
    out_words[i + 8u] = s[i + 8u] ^ cv[i];
  }
}

static void compress_chunk(const uint8_t *chunk, size_t chunk_len,
                           uint64_t chunk_counter, uint32_t extra_flags,
                           uint32_t out_cv[8]) {
  uint32_t cv[8];
  uint32_t out16[16];
  uint8_t block[B3_BLOCK_LEN];
  size_t off = 0u;
  size_t i;

  for (i = 0u; i < 8u; ++i) cv[i] = B3_IV[i];
  if (chunk_len == 0u) {
    for (i = 0u; i < B3_BLOCK_LEN; ++i) block[i] = 0u;
    compress_block(cv, block, 0u, chunk_counter,
                   B3_CHUNK_START | B3_CHUNK_END | extra_flags, out16);
    for (i = 0u; i < 8u; ++i) out_cv[i] = out16[i];
    return;
  }

  while (off < chunk_len) {
    size_t take = chunk_len - off;
    uint32_t flags = 0u;
    if (take > B3_BLOCK_LEN) take = B3_BLOCK_LEN;
    for (i = 0u; i < B3_BLOCK_LEN; ++i) {
      block[i] = i < take ? chunk[off + i] : 0u;
    }
    if (off == 0u) flags |= B3_CHUNK_START;
    if (off + take == chunk_len) flags |= B3_CHUNK_END | extra_flags;
    compress_block(cv, block, (uint32_t)take, chunk_counter, flags, out16);
    for (i = 0u; i < 8u; ++i) cv[i] = out16[i];
    off += take;
  }
  for (i = 0u; i < 8u; ++i) out_cv[i] = cv[i];
}

static void compress_parent(const uint32_t left[8], const uint32_t right[8],
                            uint32_t flags, uint32_t out_cv[8]) {
  uint8_t block[B3_BLOCK_LEN];
  uint32_t out16[16];
  size_t i;
  for (i = 0u; i < 8u; ++i) {
    store_le32(block + i * 4u, left[i]);
    store_le32(block + 32u + i * 4u, right[i]);
  }
  compress_block(B3_IV, block, B3_BLOCK_LEN, 0u, B3_PARENT | flags, out16);
  for (i = 0u; i < 8u; ++i) out_cv[i] = out16[i];
}

void capylang_blake3_128(const uint8_t *data, size_t len, uint8_t out[16]) {
  uint32_t stack[54][8];
  size_t sp = 0u;
  uint64_t chunks = 0u;
  size_t off = 0u;
  size_t i;

  if (!data || len == 0u) {
    uint32_t root_cv[8];
    compress_chunk(data, 0u, 0u, B3_ROOT, root_cv);
    for (i = 0u; i < 4u; ++i) store_le32(out + i * 4u, root_cv[i]);
    return;
  }

  if (len <= B3_CHUNK_LEN) {
    uint32_t root_cv[8];
    compress_chunk(data, len, 0u, B3_ROOT, root_cv);
    for (i = 0u; i < 4u; ++i) store_le32(out + i * 4u, root_cv[i]);
    return;
  }

  while (off < len) {
    size_t rem = len - off;
    size_t take = rem > B3_CHUNK_LEN ? B3_CHUNK_LEN : rem;
    uint32_t cv[8];
    uint64_t total_chunks;
    compress_chunk(data + off, take, chunks, 0u, cv);
    off += take;
    chunks++;
    total_chunks = chunks;
    while (off < len && (total_chunks & 1u) == 0u && sp > 0u) {
      sp--;
      compress_parent(stack[sp], cv, 0u, cv);
      total_chunks >>= 1;
    }
    for (i = 0u; i < 8u; ++i) stack[sp][i] = cv[i];
    sp++;
  }

  {
    uint32_t acc[8];
    sp--;
    for (i = 0u; i < 8u; ++i) acc[i] = stack[sp][i];
    while (sp > 0u) {
      sp--;
      compress_parent(stack[sp], acc, sp == 0u ? B3_ROOT : 0u, acc);
    }
    for (i = 0u; i < 4u; ++i) store_le32(out + i * 4u, acc[i]);
  }
}
