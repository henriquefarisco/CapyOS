/*
 * src/security/crypt_aes_xts.c
 *
 * AES-256 cipher core, XTS mode and the block_device adapter exposed
 * through `crypt_init`/`crypt_free`. Carved out of the pre-split
 * monolith `src/security/crypt.c` at the 2026-05-15 refactor so each
 * translation unit stays under the 900-line layout limit.
 *
 * Public symbols owned here:
 *   - `crypt_init` — wrap a lower block device with AES-XTS-256.
 *   - `crypt_free` — tear down the wrapper and wipe key material.
 *
 * Internal scope:
 *   - sbox / rsbox / Rcon AES constants.
 *   - aes_ctx, crypt_device structs.
 *   - aes_key_expand, aes_encrypt_block, aes_decrypt_block plus their
 *     round-state primitives (xtime, add_round_key,
 *     sub_bytes, shift_rows, mix_columns, inv_*).
 *   - XTS sector helpers (set_block_number, gf_mulx, xts_crypt).
 *   - block_device adapter callbacks (crypt_read_block,
 *     crypt_write_block) plus the static block_device_ops vtable.
 *
 * `crypt_secure_clear` is used pervasively for round-key + tweak
 * wipe; it is shared from `src/security/crypt.c` through the
 * internal header `src/security/internal/crypt_internal.h`.
 */
#include "security/crypt.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/log/klog.h"
#ifndef UNIT_TEST
#include "kernel/spinlock.h"
#endif
#include "memory/kmem.h"
#include "security/internal/aes_tables.h"
#include "security/internal/crypt_internal.h"

/* Slice 3E.4.C (2026-05-25) — `dbg_putc`/`dbg_puts`/`dbg_hex32`
 * helpers removed. The QEMU-only port 0xE9 debug console was the
 * historical sink for crypt-layer block 0 diagnostics; production
 * output now goes through `klog(KLOG_*, ...)` and
 * `klog_hex(KLOG_*, ...)`. `crypt_be32` survives as a pure utility
 * because the block-0 audit lines load big-endian u32 words from
 * the plaintext/ciphertext buffers. */
static uint32_t crypt_be32(const uint8_t *buf) {
  if (!buf) {
    return 0;
  }
  return ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
         ((uint32_t)buf[2] << 8) | (uint32_t)buf[3];
}

#define AES_BLOCKLEN 16
#define AES_256_KEYLEN 32
#define AES_256_ROUNDKEY_SIZE 240
#define AES_256_NR 14
#define CRYPT_MAX_BLOCK_SIZE 4096
#define CRYPT_RUN_MAX_BLOCKS 16u

struct aes_ctx {
  uint32_t rk_enc[60];
  uint32_t rk_dec[60];
};

struct crypt_device {
  struct block_device dev;
  struct block_device *lower;
  struct aes_ctx data_ctx;
  struct aes_ctx tweak_ctx;
  // Scratch buffer to avoid large stack allocations (kernel stack is small)
  uint8_t scratch[CRYPT_MAX_BLOCK_SIZE];
  uint8_t *run_scratch;
#ifndef UNIT_TEST
  struct mutex op_lock;
#endif
};

static inline uint32_t aes_sub_word(uint32_t w) {
  return (uint32_t)sbox[(uint8_t)w] |
         ((uint32_t)sbox[(uint8_t)(w >> 8)] << 8) |
         ((uint32_t)sbox[(uint8_t)(w >> 16)] << 16) |
         ((uint32_t)sbox[(uint8_t)(w >> 24)] << 24);
}

static inline uint32_t aes_inv_mix_col(uint32_t w) {
  return aes_td0[sbox[(uint8_t)w]] ^
         aes_rotl32(aes_td0[sbox[(uint8_t)(w >> 8)]], 8u) ^
         aes_rotl32(aes_td0[sbox[(uint8_t)(w >> 16)]], 16u) ^
         aes_rotl32(aes_td0[sbox[(uint8_t)(w >> 24)]], 24u);
}

static void aes_key_expand(struct aes_ctx *ctx, const uint8_t *key) {
  uint32_t *rk = ctx->rk_enc;
  uint32_t *rkd = ctx->rk_dec;
  for (uint32_t i = 0u; i < 8u; ++i) {
    __builtin_memcpy(&rk[i], key + i * 4u, 4u);
  }
  for (uint32_t i = 8u; i < 60u; ++i) {
    uint32_t temp = rk[i - 1u];
    if ((i & 7u) == 0u) {
      temp = aes_sub_word((temp >> 8) | (temp << 24)) ^ aes_rcon[i >> 3];
    } else if ((i & 7u) == 4u) {
      temp = aes_sub_word(temp);
    }
    rk[i] = rk[i - 8u] ^ temp;
  }
  for (uint32_t c = 0u; c < 4u; ++c) {
    rkd[c] = rk[56u + c];
    rkd[56u + c] = rk[c];
  }
  for (uint32_t r = 1u; r < AES_256_NR; ++r) {
    uint32_t sr = AES_256_NR - r;
    for (uint32_t c = 0u; c < 4u; ++c) {
      rkd[r * 4u + c] = aes_inv_mix_col(rk[sr * 4u + c]);
    }
  }
}

#define AES_ENC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk_p)                  \
  do {                                                                       \
    (t0) = aes_te0[(uint8_t)(s0)] ^                                          \
           aes_rotl32(aes_te0[(uint8_t)((s1) >> 8)], 8u) ^                   \
           aes_rotl32(aes_te0[(uint8_t)((s2) >> 16)], 16u) ^                 \
           aes_rotl32(aes_te0[(uint8_t)((s3) >> 24)], 24u) ^ (rk_p)[0];      \
    (t1) = aes_te0[(uint8_t)(s1)] ^                                          \
           aes_rotl32(aes_te0[(uint8_t)((s2) >> 8)], 8u) ^                   \
           aes_rotl32(aes_te0[(uint8_t)((s3) >> 16)], 16u) ^                 \
           aes_rotl32(aes_te0[(uint8_t)((s0) >> 24)], 24u) ^ (rk_p)[1];      \
    (t2) = aes_te0[(uint8_t)(s2)] ^                                          \
           aes_rotl32(aes_te0[(uint8_t)((s3) >> 8)], 8u) ^                   \
           aes_rotl32(aes_te0[(uint8_t)((s0) >> 16)], 16u) ^                 \
           aes_rotl32(aes_te0[(uint8_t)((s1) >> 24)], 24u) ^ (rk_p)[2];      \
    (t3) = aes_te0[(uint8_t)(s3)] ^                                          \
           aes_rotl32(aes_te0[(uint8_t)((s0) >> 8)], 8u) ^                   \
           aes_rotl32(aes_te0[(uint8_t)((s1) >> 16)], 16u) ^                 \
           aes_rotl32(aes_te0[(uint8_t)((s2) >> 24)], 24u) ^ (rk_p)[3];      \
  } while (0)

#define AES_DEC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk_p)                  \
  do {                                                                       \
    (t0) = aes_td0[(uint8_t)(s0)] ^                                          \
           aes_rotl32(aes_td0[(uint8_t)((s3) >> 8)], 8u) ^                   \
           aes_rotl32(aes_td0[(uint8_t)((s2) >> 16)], 16u) ^                 \
           aes_rotl32(aes_td0[(uint8_t)((s1) >> 24)], 24u) ^ (rk_p)[0];      \
    (t1) = aes_td0[(uint8_t)(s1)] ^                                          \
           aes_rotl32(aes_td0[(uint8_t)((s0) >> 8)], 8u) ^                   \
           aes_rotl32(aes_td0[(uint8_t)((s3) >> 16)], 16u) ^                 \
           aes_rotl32(aes_td0[(uint8_t)((s2) >> 24)], 24u) ^ (rk_p)[1];      \
    (t2) = aes_td0[(uint8_t)(s2)] ^                                          \
           aes_rotl32(aes_td0[(uint8_t)((s1) >> 8)], 8u) ^                   \
           aes_rotl32(aes_td0[(uint8_t)((s0) >> 16)], 16u) ^                 \
           aes_rotl32(aes_td0[(uint8_t)((s3) >> 24)], 24u) ^ (rk_p)[2];      \
    (t3) = aes_td0[(uint8_t)(s3)] ^                                          \
           aes_rotl32(aes_td0[(uint8_t)((s2) >> 8)], 8u) ^                   \
           aes_rotl32(aes_td0[(uint8_t)((s1) >> 16)], 16u) ^                 \
           aes_rotl32(aes_td0[(uint8_t)((s0) >> 24)], 24u) ^ (rk_p)[3];      \
  } while (0)

static void aes_encrypt_block(const struct aes_ctx *ctx,
                              const uint8_t input[16], uint8_t output[16]) {
  const uint32_t *rk = ctx->rk_enc;
  uint32_t w0, w1, w2, w3;
  uint32_t s0, s1, s2, s3, t0, t1, t2, t3;
  __builtin_memcpy(&w0, input, 4u);
  __builtin_memcpy(&w1, input + 4u, 4u);
  __builtin_memcpy(&w2, input + 8u, 4u);
  __builtin_memcpy(&w3, input + 12u, 4u);
  s0 = w0 ^ rk[0];
  s1 = w1 ^ rk[1];
  s2 = w2 ^ rk[2];
  s3 = w3 ^ rk[3];

  AES_ENC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 4);
  AES_ENC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 8);
  AES_ENC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 12);
  AES_ENC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 16);
  AES_ENC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 20);
  AES_ENC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 24);
  AES_ENC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 28);
  AES_ENC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 32);
  AES_ENC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 36);
  AES_ENC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 40);
  AES_ENC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 44);
  AES_ENC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 48);
  AES_ENC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 52);

  s0 = ((uint32_t)sbox[(uint8_t)t0] |
        ((uint32_t)sbox[(uint8_t)(t1 >> 8)] << 8) |
        ((uint32_t)sbox[(uint8_t)(t2 >> 16)] << 16) |
        ((uint32_t)sbox[(uint8_t)(t3 >> 24)] << 24)) ^ rk[56];
  s1 = ((uint32_t)sbox[(uint8_t)t1] |
        ((uint32_t)sbox[(uint8_t)(t2 >> 8)] << 8) |
        ((uint32_t)sbox[(uint8_t)(t3 >> 16)] << 16) |
        ((uint32_t)sbox[(uint8_t)(t0 >> 24)] << 24)) ^ rk[57];
  s2 = ((uint32_t)sbox[(uint8_t)t2] |
        ((uint32_t)sbox[(uint8_t)(t3 >> 8)] << 8) |
        ((uint32_t)sbox[(uint8_t)(t0 >> 16)] << 16) |
        ((uint32_t)sbox[(uint8_t)(t1 >> 24)] << 24)) ^ rk[58];
  s3 = ((uint32_t)sbox[(uint8_t)t3] |
        ((uint32_t)sbox[(uint8_t)(t0 >> 8)] << 8) |
        ((uint32_t)sbox[(uint8_t)(t1 >> 16)] << 16) |
        ((uint32_t)sbox[(uint8_t)(t2 >> 24)] << 24)) ^ rk[59];

  __builtin_memcpy(output, &s0, 4u);
  __builtin_memcpy(output + 4u, &s1, 4u);
  __builtin_memcpy(output + 8u, &s2, 4u);
  __builtin_memcpy(output + 12u, &s3, 4u);
}

static void aes_decrypt_block(const struct aes_ctx *ctx,
                              const uint8_t input[16], uint8_t output[16]) {
  const uint32_t *rk = ctx->rk_dec;
  uint32_t w0, w1, w2, w3;
  uint32_t s0, s1, s2, s3, t0, t1, t2, t3;
  __builtin_memcpy(&w0, input, 4u);
  __builtin_memcpy(&w1, input + 4u, 4u);
  __builtin_memcpy(&w2, input + 8u, 4u);
  __builtin_memcpy(&w3, input + 12u, 4u);
  s0 = w0 ^ rk[0];
  s1 = w1 ^ rk[1];
  s2 = w2 ^ rk[2];
  s3 = w3 ^ rk[3];

  AES_DEC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 4);
  AES_DEC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 8);
  AES_DEC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 12);
  AES_DEC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 16);
  AES_DEC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 20);
  AES_DEC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 24);
  AES_DEC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 28);
  AES_DEC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 32);
  AES_DEC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 36);
  AES_DEC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 40);
  AES_DEC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 44);
  AES_DEC_ROUND(s0, s1, s2, s3, t0, t1, t2, t3, rk + 48);
  AES_DEC_ROUND(t0, t1, t2, t3, s0, s1, s2, s3, rk + 52);

  s0 = ((uint32_t)rsbox[(uint8_t)t0] |
        ((uint32_t)rsbox[(uint8_t)(t3 >> 8)] << 8) |
        ((uint32_t)rsbox[(uint8_t)(t2 >> 16)] << 16) |
        ((uint32_t)rsbox[(uint8_t)(t1 >> 24)] << 24)) ^ rk[56];
  s1 = ((uint32_t)rsbox[(uint8_t)t1] |
        ((uint32_t)rsbox[(uint8_t)(t0 >> 8)] << 8) |
        ((uint32_t)rsbox[(uint8_t)(t3 >> 16)] << 16) |
        ((uint32_t)rsbox[(uint8_t)(t2 >> 24)] << 24)) ^ rk[57];
  s2 = ((uint32_t)rsbox[(uint8_t)t2] |
        ((uint32_t)rsbox[(uint8_t)(t1 >> 8)] << 8) |
        ((uint32_t)rsbox[(uint8_t)(t0 >> 16)] << 16) |
        ((uint32_t)rsbox[(uint8_t)(t3 >> 24)] << 24)) ^ rk[58];
  s3 = ((uint32_t)rsbox[(uint8_t)t3] |
        ((uint32_t)rsbox[(uint8_t)(t2 >> 8)] << 8) |
        ((uint32_t)rsbox[(uint8_t)(t1 >> 16)] << 16) |
        ((uint32_t)rsbox[(uint8_t)(t0 >> 24)] << 24)) ^ rk[59];

  __builtin_memcpy(output, &s0, 4u);
  __builtin_memcpy(output + 4u, &s1, 4u);
  __builtin_memcpy(output + 8u, &s2, 4u);
  __builtin_memcpy(output + 12u, &s3, 4u);
}

static void xts_crypt(const struct crypt_device *crypt, uint32_t block_no,
                      const uint8_t *input, uint8_t *output, int encrypt) {
  uint8_t tweak[16];
  uint8_t buffer[16];
  uint64_t tw0 = (uint64_t)block_no;
  uint64_t tw1 = 0ULL;
  __builtin_memcpy(tweak, &tw0, 8u);
  __builtin_memcpy(tweak + 8u, &tw1, 8u);
  aes_encrypt_block(&crypt->tweak_ctx, tweak, tweak);
  __builtin_memcpy(&tw0, tweak, 8u);
  __builtin_memcpy(&tw1, tweak + 8u, 8u);

  const uint32_t blocks = crypt->dev.block_size / AES_BLOCKLEN;
  for (uint32_t i = 0u; i < blocks; ++i) {
    uint64_t in0, in1, carry;
    __builtin_memcpy(&in0, input + i * 16u, 8u);
    __builtin_memcpy(&in1, input + i * 16u + 8u, 8u);
    in0 ^= tw0;
    in1 ^= tw1;
    __builtin_memcpy(buffer, &in0, 8u);
    __builtin_memcpy(buffer + 8u, &in1, 8u);
    if (encrypt) {
      aes_encrypt_block(&crypt->data_ctx, buffer, buffer);
    } else {
      aes_decrypt_block(&crypt->data_ctx, buffer, buffer);
    }
    __builtin_memcpy(&in0, buffer, 8u);
    __builtin_memcpy(&in1, buffer + 8u, 8u);
    in0 ^= tw0;
    in1 ^= tw1;
    __builtin_memcpy(output + i * 16u, &in0, 8u);
    __builtin_memcpy(output + i * 16u + 8u, &in1, 8u);

    carry = (tw1 >> 63) ? 0x87ULL : 0ULL;
    tw1 = (tw1 << 1) | (tw0 >> 63);
    tw0 = (tw0 << 1) ^ carry;
  }
  crypt_secure_clear(buffer, sizeof(buffer));
  crypt_secure_clear(tweak, sizeof(tweak));
}

static int crypt_operation_begin(struct crypt_device *crypt) {
  if (!crypt)
    return 0;
#ifndef UNIT_TEST
  mutex_lock(&crypt->op_lock);
#endif
  return 1;
}

static void crypt_operation_end(struct crypt_device *crypt) {
#ifndef UNIT_TEST
  mutex_unlock(&crypt->op_lock);
#else
  (void)crypt;
#endif
}

static int crypt_read_block(void *ctx, uint32_t block_no, void *buffer) {
  struct crypt_device *crypt = (struct crypt_device *)ctx;
  if (!crypt || !buffer || crypt->dev.block_size != CRYPT_MAX_BLOCK_SIZE ||
      !crypt_operation_begin(crypt))
    return -1;
  uint8_t *temp = crypt->scratch;
  if (block_device_read(crypt->lower, block_no, temp) != 0) {
    klog_hex(KLOG_ERROR, "[crypt] lower read fail blk=", (uint64_t)block_no);
    crypt_secure_clear(temp, CRYPT_MAX_BLOCK_SIZE);
    crypt_operation_end(crypt);
    return -1;
  }
  if (block_no == 0) {
    /* Slice 3E.4.C audit: ciphertext snapshot of block 0 just after
     * lower read, before XTS decryption. The chained "r W0 W1\n"
     * dbg_* sequence collapses into two structured klog entries. */
    klog_hex(KLOG_INFO, "[crypt] blk0 read cipher word0=",
             (uint64_t)crypt_be32(temp));
    klog_hex(KLOG_INFO, "[crypt] blk0 read cipher word1=",
             (uint64_t)crypt_be32(temp + 4));
  }
  xts_crypt(crypt, block_no, temp, (uint8_t *)buffer, 0);
  if (block_no == 0) {
    /* Slice 3E.4.C audit: plaintext snapshot of block 0 after XTS
     * decryption. The chained "D W0 W1\n" dbg_* sequence collapses
     * into two structured klog entries. */
    klog_hex(KLOG_INFO, "[crypt] blk0 read plain word0=",
             (uint64_t)crypt_be32((const uint8_t *)buffer));
    klog_hex(KLOG_INFO, "[crypt] blk0 read plain word1=",
             (uint64_t)crypt_be32((const uint8_t *)buffer + 4));
  }
  crypt_secure_clear(temp, CRYPT_MAX_BLOCK_SIZE);
  crypt_operation_end(crypt);
  return 0;
}

static int crypt_write_block(void *ctx, uint32_t block_no, const void *buffer) {
  struct crypt_device *crypt = (struct crypt_device *)ctx;
  if (!crypt || !buffer || crypt->dev.block_size != CRYPT_MAX_BLOCK_SIZE ||
      !crypt_operation_begin(crypt))
    return -1;
  uint8_t *temp = crypt->scratch;
  if (block_no == 0) {
    /* Slice 3E.4.C audit: plaintext snapshot of block 0 before XTS
     * encryption. The chained "C W0 W1\n" dbg_* sequence collapses
     * into two structured klog entries. */
    klog_hex(KLOG_INFO, "[crypt] blk0 write plain word0=",
             (uint64_t)crypt_be32((const uint8_t *)buffer));
    klog_hex(KLOG_INFO, "[crypt] blk0 write plain word1=",
             (uint64_t)crypt_be32((const uint8_t *)buffer + 4));
  }
  xts_crypt(crypt, block_no, (const uint8_t *)buffer, temp, 1);
  if (block_no == 0) {
    /* Slice 3E.4.C audit: ciphertext snapshot of block 0 after XTS
     * encryption, before lower-device write. The chained "c W0 W1\n"
     * dbg_* sequence collapses into two structured klog entries. */
    klog_hex(KLOG_INFO, "[crypt] blk0 write cipher word0=",
             (uint64_t)crypt_be32(temp));
    klog_hex(KLOG_INFO, "[crypt] blk0 write cipher word1=",
             (uint64_t)crypt_be32(temp + 4));
  }
  int result = block_device_write(crypt->lower, block_no, temp);
  if (result != 0) {
    klog_hex(KLOG_ERROR, "[crypt] lower write fail blk=", (uint64_t)block_no);
  }
  crypt_secure_clear(temp, CRYPT_MAX_BLOCK_SIZE);
  crypt_operation_end(crypt);
  return result;
}

static enum block_io_error_class crypt_read_run_ex(void *ctx, uint32_t first,
                                                   uint32_t count,
                                                   void *buffer) {
  struct crypt_device *crypt = (struct crypt_device *)ctx;
  uint8_t *dst = (uint8_t *)buffer;
  if (!crypt || !dst || !count || count > CRYPT_RUN_MAX_BLOCKS ||
      crypt->dev.block_size != CRYPT_MAX_BLOCK_SIZE ||
      first >= crypt->dev.block_count ||
      count > crypt->dev.block_count - first ||
      !crypt_operation_begin(crypt)) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  if (!crypt->run_scratch) {
    for (uint32_t i = 0; i < count; ++i) {
      if (block_device_read(crypt->lower, first + i, crypt->scratch) != 0) {
        crypt_secure_clear(crypt->scratch, CRYPT_MAX_BLOCK_SIZE);
        crypt_operation_end(crypt);
        return BLOCK_IO_ERR_PERMANENT;
      }
      xts_crypt(crypt, first + i, crypt->scratch,
                dst + (size_t)i * CRYPT_MAX_BLOCK_SIZE, 0);
    }
    crypt_secure_clear(crypt->scratch, CRYPT_MAX_BLOCK_SIZE);
    crypt_operation_end(crypt);
    return BLOCK_IO_OK;
  }
  if (block_device_read_run(crypt->lower, first, count, crypt->run_scratch) !=
      0) {
    crypt_secure_clear(crypt->run_scratch,
                       (size_t)count * CRYPT_MAX_BLOCK_SIZE);
    crypt_operation_end(crypt);
    return BLOCK_IO_ERR_PERMANENT;
  }
  for (uint32_t i = 0; i < count; ++i) {
    xts_crypt(crypt, first + i,
              crypt->run_scratch + (size_t)i * CRYPT_MAX_BLOCK_SIZE,
              dst + (size_t)i * CRYPT_MAX_BLOCK_SIZE, 0);
  }
  crypt_secure_clear(crypt->run_scratch, (size_t)count * CRYPT_MAX_BLOCK_SIZE);
  crypt_operation_end(crypt);
  return BLOCK_IO_OK;
}

static enum block_io_error_class crypt_write_run_ex(void *ctx, uint32_t first,
                                                    uint32_t count,
                                                    const void *buffer) {
  struct crypt_device *crypt = (struct crypt_device *)ctx;
  const uint8_t *src = (const uint8_t *)buffer;
  int rc = 0;
  if (!crypt || !src || !count || count > CRYPT_RUN_MAX_BLOCKS ||
      crypt->dev.block_size != CRYPT_MAX_BLOCK_SIZE ||
      first >= crypt->dev.block_count ||
      count > crypt->dev.block_count - first ||
      !crypt_operation_begin(crypt)) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  if (!crypt->run_scratch) {
    for (uint32_t i = 0; i < count; ++i) {
      xts_crypt(crypt, first + i, src + (size_t)i * CRYPT_MAX_BLOCK_SIZE,
                crypt->scratch, 1);
      if (block_device_write(crypt->lower, first + i, crypt->scratch) != 0) {
        crypt_secure_clear(crypt->scratch, CRYPT_MAX_BLOCK_SIZE);
        crypt_operation_end(crypt);
        return BLOCK_IO_ERR_PERMANENT;
      }
    }
    crypt_secure_clear(crypt->scratch, CRYPT_MAX_BLOCK_SIZE);
    crypt_operation_end(crypt);
    return BLOCK_IO_OK;
  }
  for (uint32_t i = 0; i < count; ++i) {
    xts_crypt(crypt, first + i, src + (size_t)i * CRYPT_MAX_BLOCK_SIZE,
              crypt->run_scratch + (size_t)i * CRYPT_MAX_BLOCK_SIZE, 1);
  }
  rc = block_device_write_run(crypt->lower, first, count, crypt->run_scratch);
  crypt_secure_clear(crypt->run_scratch, (size_t)count * CRYPT_MAX_BLOCK_SIZE);
  crypt_operation_end(crypt);
  return rc == 0 ? BLOCK_IO_OK : BLOCK_IO_ERR_PERMANENT;
}

static enum block_io_error_class crypt_flush_ex(void *ctx) {
  struct crypt_device *crypt = (struct crypt_device *)ctx;
  enum block_io_error_class cls;
  if (!crypt || !crypt->lower || !crypt_operation_begin(crypt))
    return BLOCK_IO_ERR_PERMANENT;
  cls = block_device_flush_once_ex(crypt->lower);
  crypt_operation_end(crypt);
  return cls;
}

static const struct block_device_ops crypt_ops = {
    .read_block = crypt_read_block,
    .write_block = crypt_write_block,
    .read_run_ex = crypt_read_run_ex,
    .read_run_max = CRYPT_RUN_MAX_BLOCKS,
    .write_run_ex = crypt_write_run_ex,
    .write_run_max = CRYPT_RUN_MAX_BLOCKS,
};

static const struct block_device_ops crypt_flush_ops = {
    .read_block = crypt_read_block,
    .write_block = crypt_write_block,
    .flush_ex = crypt_flush_ex,
    .read_run_ex = crypt_read_run_ex,
    .read_run_max = CRYPT_RUN_MAX_BLOCKS,
    .write_run_ex = crypt_write_run_ex,
    .write_run_max = CRYPT_RUN_MAX_BLOCKS,
};

struct block_device *crypt_init(struct block_device *lower,
                                const uint8_t key1[CRYPT_KEY_SIZE],
                                const uint8_t key2[CRYPT_KEY_SIZE]) {
  if (!lower || !key1 || !key2) {
    return NULL;
  }
  if (lower->block_size != CRYPT_MAX_BLOCK_SIZE) {
    return NULL;
  }

  struct crypt_device *crypt =
      (struct crypt_device *)kalloc(sizeof(struct crypt_device));
  if (!crypt) {
    return NULL;
  }
  for (size_t i = 0; i < sizeof(struct crypt_device); ++i) {
    ((uint8_t *)crypt)[i] = 0;
  }

  aes_key_expand(&crypt->data_ctx, key1);
  aes_key_expand(&crypt->tweak_ctx, key2);

  crypt->lower = lower;
#ifndef UNIT_TEST
  mutex_init(&crypt->op_lock);
#endif
  crypt->run_scratch =
      (uint8_t *)kalloc((size_t)CRYPT_RUN_MAX_BLOCKS * CRYPT_MAX_BLOCK_SIZE);
  crypt->dev.name = "crypt";
  crypt->dev.block_size = lower->block_size;
  crypt->dev.block_count = lower->block_count;
  crypt->dev.ctx = crypt;
  crypt->dev.ops = block_device_supports_flush(lower) ? &crypt_flush_ops
                                                       : &crypt_ops;

  return &crypt->dev;
}

void crypt_free(struct block_device *dev) {
  if (!dev || (dev->ops != &crypt_ops && dev->ops != &crypt_flush_ops)) {
    return;
  }
  // dev->ctx points to the start of struct crypt_device
  struct crypt_device *crypt = (struct crypt_device *)dev->ctx;
  if (!crypt_operation_begin(crypt))
    return;

  if (crypt->run_scratch) {
    crypt_secure_clear(crypt->run_scratch,
                       (size_t)CRYPT_RUN_MAX_BLOCKS * CRYPT_MAX_BLOCK_SIZE);
    kfree(crypt->run_scratch);
    crypt->run_scratch = NULL;
  }

  // Clear sensitive data before freeing
  crypt_secure_clear((uint8_t *)crypt, sizeof(struct crypt_device));

  kfree(crypt);
}
