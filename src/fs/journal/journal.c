#include "fs/journal.h"
#include "memory/kmem.h"
#include "security/crypt.h"
#include <stddef.h>

static const uint8_t JOURNAL_HMAC_DOMAIN[] = "CAPYJRNL2";

static void journal_zero_bytes(uint8_t *buf, size_t len) {
  size_t i = 0;
  while (i < len && (((uintptr_t)(buf + i)) & 7u) != 0u) {
    buf[i++] = 0;
  }
  while (i + 8u <= len) {
    *(uint64_t *)(void *)(buf + i) = 0ULL;
    i += 8u;
  }
  for (; i < len; i++) buf[i] = 0;
}

static void journal_copy_bytes(uint8_t *dst, const uint8_t *src, size_t len) {
  size_t i = 0;
  if ((((uintptr_t)dst ^ (uintptr_t)src) & 7u) == 0u) {
    while (i < len && (((uintptr_t)(dst + i)) & 7u) != 0u) {
      dst[i] = src[i];
      i++;
    }
    while (i + 8u <= len) {
      *(uint64_t *)(void *)(dst + i) = *(const uint64_t *)(const void *)(src + i);
      i += 8u;
    }
  }
  for (; i < len; i++) dst[i] = src[i];
}

static int journal_constant_time_eq(const uint8_t *a, const uint8_t *b,
                                     size_t len) {
  volatile uint8_t diff = 0;
  for (size_t i = 0; i < len; i++) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0 ? 1 : 0;
}

/* Compute HMAC-SHA256 truncated to JOURNAL_HMAC_TAG_SIZE over a stable
 * layout binding header fields, refs and payload. The format is:
 *   "CAPYJRNL2" | u64(sequence) | u32(block_count) | refs[] | payload
 * Sequence + block_count are encoded little-endian to match the on-disk
 * representation written by the rest of the journal code. */
static void journal_compute_hmac(const struct journal *j, uint64_t sequence,
                                  uint32_t block_count,
                                  const struct journal_block_ref *refs,
                                  const uint8_t *payload, uint32_t payload_len,
                                  uint8_t out_tag[JOURNAL_HMAC_TAG_SIZE]) {
  uint8_t header_buf[sizeof(JOURNAL_HMAC_DOMAIN) + 8 + 4];
  size_t hpos = 0;
  for (size_t i = 0; i < sizeof(JOURNAL_HMAC_DOMAIN) - 1; i++) {
    header_buf[hpos++] = JOURNAL_HMAC_DOMAIN[i];
  }
  for (int i = 0; i < 8; i++) {
    header_buf[hpos++] = (uint8_t)((sequence >> (i * 8)) & 0xFFu);
  }
  for (int i = 0; i < 4; i++) {
    header_buf[hpos++] = (uint8_t)((block_count >> (i * 8)) & 0xFFu);
  }

  size_t refs_bytes = (size_t)block_count * sizeof(struct journal_block_ref);
  size_t total = hpos + refs_bytes + (size_t)payload_len;

  uint8_t *scratch = (uint8_t *)kmalloc(total);
  uint8_t mac[SHA256_DIGEST_SIZE];
  if (!scratch) {
    /* Out of memory: emit zero tag (replay will reject mismatch). */
    journal_zero_bytes(out_tag, JOURNAL_HMAC_TAG_SIZE);
    return;
  }
  size_t pos = 0;
  journal_copy_bytes(scratch + pos, header_buf, hpos);
  pos += hpos;
  if (refs_bytes && refs) {
    journal_copy_bytes(scratch + pos, (const uint8_t *)refs, refs_bytes);
    pos += refs_bytes;
  }
  if (payload_len && payload) {
    journal_copy_bytes(scratch + pos, payload, payload_len);
    pos += payload_len;
  }

  crypt_hmac_sha256(j->hmac_key, j->hmac_key_len, scratch, total, mac);
  journal_copy_bytes(out_tag, mac, JOURNAL_HMAC_TAG_SIZE);
  journal_zero_bytes(scratch, total);
  kfree(scratch);
}

static const uint32_t journal_crc32_tbl[256] = {
    0x00000000u, 0x77073096u, 0xee0e612cu, 0x990951bau, 0x076dc419u, 0x706af48fu, 0xe963a535u, 0x9e6495a3u,
    0x0edb8832u, 0x79dcb8a4u, 0xe0d5e91eu, 0x97d2d988u, 0x09b64c2bu, 0x7eb17cbdu, 0xe7b82d07u, 0x90bf1d91u,
    0x1db71064u, 0x6ab020f2u, 0xf3b97148u, 0x84be41deu, 0x1adad47du, 0x6ddde4ebu, 0xf4d4b551u, 0x83d385c7u,
    0x136c9856u, 0x646ba8c0u, 0xfd62f97au, 0x8a65c9ecu, 0x14015c4fu, 0x63066cd9u, 0xfa0f3d63u, 0x8d080df5u,
    0x3b6e20c8u, 0x4c69105eu, 0xd56041e4u, 0xa2677172u, 0x3c03e4d1u, 0x4b04d447u, 0xd20d85fdu, 0xa50ab56bu,
    0x35b5a8fau, 0x42b2986cu, 0xdbbbc9d6u, 0xacbcf940u, 0x32d86ce3u, 0x45df5c75u, 0xdcd60dcfu, 0xabd13d59u,
    0x26d930acu, 0x51de003au, 0xc8d75180u, 0xbfd06116u, 0x21b4f4b5u, 0x56b3c423u, 0xcfba9599u, 0xb8bda50fu,
    0x2802b89eu, 0x5f058808u, 0xc60cd9b2u, 0xb10be924u, 0x2f6f7c87u, 0x58684c11u, 0xc1611dabu, 0xb6662d3du,
    0x76dc4190u, 0x01db7106u, 0x98d220bcu, 0xefd5102au, 0x71b18589u, 0x06b6b51fu, 0x9fbfe4a5u, 0xe8b8d433u,
    0x7807c9a2u, 0x0f00f934u, 0x9609a88eu, 0xe10e9818u, 0x7f6a0dbbu, 0x086d3d2du, 0x91646c97u, 0xe6635c01u,
    0x6b6b51f4u, 0x1c6c6162u, 0x856530d8u, 0xf262004eu, 0x6c0695edu, 0x1b01a57bu, 0x8208f4c1u, 0xf50fc457u,
    0x65b0d9c6u, 0x12b7e950u, 0x8bbeb8eau, 0xfcb9887cu, 0x62dd1ddfu, 0x15da2d49u, 0x8cd37cf3u, 0xfbd44c65u,
    0x4db26158u, 0x3ab551ceu, 0xa3bc0074u, 0xd4bb30e2u, 0x4adfa541u, 0x3dd895d7u, 0xa4d1c46du, 0xd3d6f4fbu,
    0x4369e96au, 0x346ed9fcu, 0xad678846u, 0xda60b8d0u, 0x44042d73u, 0x33031de5u, 0xaa0a4c5fu, 0xdd0d7cc9u,
    0x5005713cu, 0x270241aau, 0xbe0b1010u, 0xc90c2086u, 0x5768b525u, 0x206f85b3u, 0xb966d409u, 0xce61e49fu,
    0x5edef90eu, 0x29d9c998u, 0xb0d09822u, 0xc7d7a8b4u, 0x59b33d17u, 0x2eb40d81u, 0xb7bd5c3bu, 0xc0ba6cadu,
    0xedb88320u, 0x9abfb3b6u, 0x03b6e20cu, 0x74b1d29au, 0xead54739u, 0x9dd277afu, 0x04db2615u, 0x73dc1683u,
    0xe3630b12u, 0x94643b84u, 0x0d6d6a3eu, 0x7a6a5aa8u, 0xe40ecf0bu, 0x9309ff9du, 0x0a00ae27u, 0x7d079eb1u,
    0xf00f9344u, 0x8708a3d2u, 0x1e01f268u, 0x6906c2feu, 0xf762575du, 0x806567cbu, 0x196c3671u, 0x6e6b06e7u,
    0xfed41b76u, 0x89d32be0u, 0x10da7a5au, 0x67dd4accu, 0xf9b9df6fu, 0x8ebeeff9u, 0x17b7be43u, 0x60b08ed5u,
    0xd6d6a3e8u, 0xa1d1937eu, 0x38d8c2c4u, 0x4fdff252u, 0xd1bb67f1u, 0xa6bc5767u, 0x3fb506ddu, 0x48b2364bu,
    0xd80d2bdau, 0xaf0a1b4cu, 0x36034af6u, 0x41047a60u, 0xdf60efc3u, 0xa867df55u, 0x316e8eefu, 0x4669be79u,
    0xcb61b38cu, 0xbc66831au, 0x256fd2a0u, 0x5268e236u, 0xcc0c7795u, 0xbb0b4703u, 0x220216b9u, 0x5505262fu,
    0xc5ba3bbeu, 0xb2bd0b28u, 0x2bb45a92u, 0x5cb36a04u, 0xc2d7ffa7u, 0xb5d0cf31u, 0x2cd99e8bu, 0x5bdeae1du,
    0x9b64c2b0u, 0xec63f226u, 0x756aa39cu, 0x026d930au, 0x9c0906a9u, 0xeb0e363fu, 0x72076785u, 0x05005713u,
    0x95bf4a82u, 0xe2b87a14u, 0x7bb12baeu, 0x0cb61b38u, 0x92d28e9bu, 0xe5d5be0du, 0x7cdcefb7u, 0x0bdbdf21u,
    0x86d3d2d4u, 0xf1d4e242u, 0x68ddb3f8u, 0x1fda836eu, 0x81be16cdu, 0xf6b9265bu, 0x6fb077e1u, 0x18b74777u,
    0x88085ae6u, 0xff0f6a70u, 0x66063bcau, 0x11010b5cu, 0x8f659effu, 0xf862ae69u, 0x616bffd3u, 0x166ccf45u,
    0xa00ae278u, 0xd70dd2eeu, 0x4e048354u, 0x3903b3c2u, 0xa7672661u, 0xd06016f7u, 0x4969474du, 0x3e6e77dbu,
    0xaed16a4au, 0xd9d65adcu, 0x40df0b66u, 0x37d83bf0u, 0xa9bcae53u, 0xdebb9ec5u, 0x47b2cf7fu, 0x30b5ffe9u,
    0xbdbdf21cu, 0xcabac28au, 0x53b39330u, 0x24b4a3a6u, 0xbad03605u, 0xcdd70693u, 0x54de5729u, 0x23d967bfu,
    0xb3667a2eu, 0xc4614ab8u, 0x5d681b02u, 0x2a6f2b94u, 0xb40bbe37u, 0xc30c8ea1u, 0x5a05df1bu, 0x2d02ef8du};

static uint32_t journal_crc32(const void *data, size_t len) {
  const uint8_t *p = (const uint8_t *)data;
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; i++) {
    crc = (crc >> 8) ^ journal_crc32_tbl[(crc ^ p[i]) & 0xFFu];
  }
  return ~crc;
}

static uint32_t journal_sb_crc32(const struct journal_superblock *sb) {
  return journal_crc32(sb, offsetof(struct journal_superblock, checksum));
}

static uint32_t journal_entry_crc32(const uint8_t *block_buf, uint32_t bs) {
  const uint8_t *p = block_buf;
  uint32_t crc = 0xFFFFFFFFu;
  size_t csum_off = offsetof(struct journal_entry_header, checksum);
  for (size_t i = 0; i < (size_t)bs; i++) {
    uint8_t byte = (i >= csum_off && i < csum_off + sizeof(uint32_t)) ? 0u : p[i];
    crc = (crc >> 8) ^ journal_crc32_tbl[(crc ^ byte) & 0xFFu];
  }
  return ~crc;
}

static int journal_flush_dev(struct journal *j) {
  if (!j || !j->dev) return -1;
  if (!block_device_supports_flush(j->dev)) return 0;
  return block_device_flush(j->dev);
}

static int journal_read_block(struct journal *j, uint64_t block, void *buf) {
  if (!j || !j->dev) return -1;
  return block_device_read(j->dev, (uint32_t)(j->start_block + block), buf);
}

static int journal_write_block(struct journal *j, uint64_t block,
                                const void *buf) {
  if (!j || !j->dev) return -1;
  return block_device_write(j->dev, (uint32_t)(j->start_block + block), buf);
}

static int journal_write_blocks(struct journal *j, uint64_t first_block,
                                 uint32_t count, const void *buf) {
  if (!j || !j->dev || !buf) return -1;
  if (count == 0u) return 0;
  if (count == 1u) return journal_write_block(j, first_block, buf);
  uint32_t max_run = 1u;
  if (j->dev->ops && j->dev->ops->write_run_ex &&
      j->dev->ops->write_run_max >= 2u) {
    max_run = j->dev->ops->write_run_max;
  }
  const uint8_t *src = (const uint8_t *)buf;
  uint32_t bs = j->dev->block_size;
  uint32_t done = 0u;
  while (done < count) {
    uint32_t chunk = count - done;
    if (chunk > max_run) chunk = max_run;
    int rc = (chunk > 1u)
                 ? block_device_write_run(
                       j->dev, (uint32_t)(j->start_block + first_block + done),
                       chunk, src + (size_t)done * bs)
                 : block_device_write(
                       j->dev, (uint32_t)(j->start_block + first_block + done),
                       src + (size_t)done * bs);
    if (rc != 0) return -1;
    done += chunk;
    if (done < count) block_device_yield();
  }
  return 0;
}

static int journal_persist_sb(struct journal *j) {
  uint8_t *sb_buf = NULL;
  int r = 0;
  if (!j || !j->dev) return -1;
  j->sb.checksum = journal_sb_crc32(&j->sb);
  sb_buf = j->buffer ? j->buffer : (uint8_t *)kmalloc(j->dev->block_size);
  if (!sb_buf) return -1;
  journal_zero_bytes(sb_buf, j->dev->block_size);
  size_t copy_len = sizeof(j->sb);
  if (copy_len > j->dev->block_size) copy_len = j->dev->block_size;
  journal_copy_bytes(sb_buf, (const uint8_t *)&j->sb, copy_len);
  r = journal_write_block(j, 0, sb_buf);
  if (sb_buf != j->buffer) kfree(sb_buf);
  if (r != 0) return r;
  return journal_flush_dev(j);
}

static int journal_format_with_version(struct journal *j,
                                        struct block_device *dev,
                                        uint64_t start_block,
                                        uint32_t block_count,
                                        uint32_t version) {
  if (!j || !dev || block_count < 4) return -1;

  j->dev = dev;
  j->start_block = start_block;
  j->block_count = block_count;
  j->buffer = NULL;
  j->buffer_size = 0;

  journal_zero_bytes((uint8_t *)&j->sb, sizeof(j->sb));
  j->sb.magic = JOURNAL_MAGIC;
  j->sb.version = version;
  j->sb.block_size = dev->block_size;
  j->sb.block_count = block_count - 1;
  j->sb.head = 0;
  j->sb.tail = 0;
  j->sb.sequence = 1;

  uint8_t *zero = (uint8_t *)kmalloc(dev->block_size);
  if (!zero) return -1;
  for (uint32_t i = 0; i < dev->block_size; i++) zero[i] = 0;

  for (uint32_t i = 0; i < block_count; i++) {
    if (journal_write_block(j, i, zero) != 0) {
      kfree(zero);
      return -1;
    }
  }
  kfree(zero);

  j->buffer_size = dev->block_size;
  j->buffer = (uint8_t *)kmalloc(j->buffer_size);
  if (!j->buffer) return -1;

  int r = journal_persist_sb(j);
  if (r != 0) {
    kfree(j->buffer);
    j->buffer = NULL;
    j->buffer_size = 0;
    return r;
  }

  j->current_sequence = j->sb.sequence;
  j->dirty = 0;
  j->replaying = 0;
  return 0;
}

int journal_format(struct journal *j, struct block_device *dev,
                   uint64_t start_block, uint32_t block_count) {
  int r = journal_format_with_version(j, dev, start_block, block_count,
                                      JOURNAL_VERSION);
  if (r == 0 && j) {
    journal_zero_bytes(j->hmac_key, JOURNAL_HMAC_KEY_MAX);
    j->hmac_key_len = 0;
  }
  return r;
}

int journal_format_authenticated(struct journal *j, struct block_device *dev,
                                 uint64_t start_block, uint32_t block_count,
                                 const uint8_t *key, uint32_t key_len) {
  if (!key || key_len == 0 || key_len > JOURNAL_HMAC_KEY_MAX) return -1;
  int r = journal_format_with_version(j, dev, start_block, block_count,
                                      JOURNAL_VERSION_AUTH);
  if (r != 0) return r;
  journal_zero_bytes(j->hmac_key, JOURNAL_HMAC_KEY_MAX);
  for (uint32_t i = 0; i < key_len; i++) j->hmac_key[i] = key[i];
  j->hmac_key_len = key_len;
  return 0;
}

int journal_set_hmac_key(struct journal *j, const uint8_t *key,
                         uint32_t key_len) {
  if (!j) return -1;
  if (!key || key_len == 0) {
    journal_zero_bytes(j->hmac_key, JOURNAL_HMAC_KEY_MAX);
    j->hmac_key_len = 0;
    return 0;
  }
  if (key_len > JOURNAL_HMAC_KEY_MAX) return -1;
  journal_zero_bytes(j->hmac_key, JOURNAL_HMAC_KEY_MAX);
  for (uint32_t i = 0; i < key_len; i++) j->hmac_key[i] = key[i];
  j->hmac_key_len = key_len;
  return 0;
}

int journal_is_authenticated(const struct journal *j) {
  if (!j) return 0;
  return (j->sb.version == JOURNAL_VERSION_AUTH && j->hmac_key_len > 0) ? 1 : 0;
}

int journal_init(struct journal *j, struct block_device *dev,
                 uint64_t start_block, uint32_t block_count) {
  if (!j || !dev) return -1;

  j->dev = dev;
  j->start_block = start_block;
  j->block_count = block_count;
  j->dirty = 0;
  j->replaying = 0;
  journal_zero_bytes(j->hmac_key, JOURNAL_HMAC_KEY_MAX);
  j->hmac_key_len = 0;

  uint8_t *sb_buf = (uint8_t *)kmalloc(dev->block_size);
  if (!sb_buf) return -1;

  int r = journal_read_block(j, 0, sb_buf);
  if (r != 0) { kfree(sb_buf); return -1; }

  uint8_t *dst = (uint8_t *)&j->sb;
  for (size_t i = 0; i < sizeof(j->sb); i++) dst[i] = sb_buf[i];
  kfree(sb_buf);

  if (j->sb.magic != JOURNAL_MAGIC) return -1;
  if (j->sb.version != JOURNAL_VERSION &&
      j->sb.version != JOURNAL_VERSION_AUTH) {
    return -1;
  }
  if (j->sb.block_size != dev->block_size ||
      j->sb.block_count == 0u ||
      j->sb.block_count != block_count - 1u ||
      j->sb.head >= j->sb.block_count ||
      j->sb.tail >= j->sb.block_count ||
      j->sb.checksum != journal_sb_crc32(&j->sb)) {
    return -1;
  }

  j->current_sequence = j->sb.sequence;

  j->buffer_size = dev->block_size;
  j->buffer = (uint8_t *)kmalloc(j->buffer_size);
  if (!j->buffer) return -1;

  return 0;
}

int journal_needs_replay(struct journal *j) {
  if (!j) return 0;
  return (j->sb.head != j->sb.tail) ? 1 : 0;
}

/* Helper: read 16 bytes of HMAC tag from a COMMIT block buffer.
 * Tag is stored at offset sizeof(journal_entry_header) within the block. */
static void journal_extract_commit_tag(const uint8_t *commit_block,
                                        uint8_t out_tag[JOURNAL_HMAC_TAG_SIZE]) {
  const uint8_t *src = commit_block + sizeof(struct journal_entry_header);
  for (size_t i = 0; i < JOURNAL_HMAC_TAG_SIZE; i++) out_tag[i] = src[i];
}

int journal_replay(struct journal *j) {
  if (!j || !journal_needs_replay(j)) return 0;
  /* Refuse to silently degrade an authenticated journal to a legacy replay
   * if no HMAC key is configured: that would let unauthenticated metadata
   * be applied to disk. Caller must set the key first. */
  if (j->sb.version == JOURNAL_VERSION_AUTH && j->hmac_key_len == 0) {
    return -1;
  }
  j->replaying = 1;
  int authenticated = journal_is_authenticated(j);

  uint32_t pos = j->sb.tail;
  uint8_t *buf = (uint8_t *)kmalloc(j->dev->block_size);
  if (!buf) { j->replaying = 0; return -1; }

  uint8_t *commit_buf = NULL;
  uint8_t *staged_payload = NULL;
  if (authenticated) {
    commit_buf = (uint8_t *)kmalloc(j->dev->block_size);
    staged_payload = (uint8_t *)kmalloc(
        (size_t)JOURNAL_ENTRY_MAX_BLOCKS * j->dev->block_size);
    if (!commit_buf || !staged_payload) {
      if (commit_buf) kfree(commit_buf);
      if (staged_payload) kfree(staged_payload);
      kfree(buf);
      j->replaying = 0;
      return -1;
    }
  }

  int integrity_ok = 1;

  while (pos != j->sb.head) {
    int r = journal_read_block(j, 1 + pos, buf);
    if (r != 0) break;

    struct journal_entry_header *hdr = (struct journal_entry_header *)buf;
    if (hdr->magic != JOURNAL_MAGIC) break;
    if (hdr->checksum != journal_entry_crc32(buf, j->dev->block_size)) {
      if (authenticated) integrity_ok = 0;
      break;
    }

    if (hdr->type == JOURNAL_ENTRY_COMMIT) {
      pos = (pos + 1) % j->sb.block_count;
      continue;
    }

    if (hdr->type == JOURNAL_ENTRY_WRITE_META && hdr->block_count > 0) {
      uint32_t bs = j->dev->block_size;
      uint32_t blk_count = hdr->block_count;
      if (blk_count > JOURNAL_ENTRY_MAX_BLOCKS) {
        integrity_ok = 0;
        break;
      }

      struct journal_block_ref refs_copy[JOURNAL_ENTRY_MAX_BLOCKS];
      const struct journal_block_ref *refs_src =
          (const struct journal_block_ref *)
              (buf + sizeof(struct journal_entry_header));
      int bad_ref = 0;
      for (uint32_t i = 0; i < blk_count; i++) {
        refs_copy[i] = refs_src[i];
        if (refs_copy[i].target_block >= j->dev->block_count ||
            (refs_copy[i].target_block >= j->start_block &&
             refs_copy[i].target_block < j->start_block + j->block_count)) {
          bad_ref = 1;
        }
      }
      if (bad_ref) {
        integrity_ok = 0;
        break;
      }

      uint32_t data_pos = (pos + 1) % j->sb.block_count;

      if (!authenticated) {
        /* Legacy v1 path: stage blocks and verify trailing COMMIT block before
         * applying so an uncommitted/torn tail transaction never corrupts disk. */
        uint8_t *v1_stage =
            (uint8_t *)kmalloc((size_t)blk_count * (size_t)bs);
        uint8_t *v1_commit = (uint8_t *)kmalloc(bs);
        uint32_t got = 0;
        if (!v1_stage || !v1_commit) {
          if (v1_stage) kfree(v1_stage);
          if (v1_commit) kfree(v1_commit);
          integrity_ok = 0;
          break;
        }
        for (uint32_t b = 0; b < blk_count && data_pos != j->sb.head; b++) {
          if (journal_read_block(j, 1 + data_pos, v1_stage + (size_t)b * bs) != 0)
            break;
          got++;
          data_pos = (data_pos + 1) % j->sb.block_count;
        }
        if (got != blk_count || data_pos == j->sb.head ||
            journal_read_block(j, 1 + data_pos, v1_commit) != 0) {
          kfree(v1_stage);
          kfree(v1_commit);
          break;
        }
        const struct journal_entry_header *ch =
            (const struct journal_entry_header *)v1_commit;
        if (ch->magic != JOURNAL_MAGIC || ch->type != JOURNAL_ENTRY_COMMIT ||
            ch->sequence != hdr->sequence ||
            ch->checksum != journal_entry_crc32(v1_commit, bs)) {
          kfree(v1_stage);
          kfree(v1_commit);
          break;
        }
        for (uint32_t b = 0; b < blk_count; b++) {
          if (block_device_write(j->dev, (uint32_t)refs_copy[b].target_block,
                                 v1_stage + (size_t)b * bs) != 0) {
            integrity_ok = 0;
            break;
          }
        }
        kfree(v1_stage);
        kfree(v1_commit);
        if (!integrity_ok) break;
        data_pos = (data_pos + 1) % j->sb.block_count;
        pos = data_pos;
        continue;
      }

      /* Authenticated path: stage payload, verify HMAC against the
       * matching COMMIT block before applying any write. */
      uint32_t staged_blocks = 0;
      int read_ok = 1;
      for (uint32_t b = 0; b < blk_count && data_pos != j->sb.head; b++) {
        r = journal_read_block(j, 1 + data_pos,
                               staged_payload + (size_t)b * bs);
        if (r != 0) { read_ok = 0; break; }
        staged_blocks++;
        data_pos = (data_pos + 1) % j->sb.block_count;
      }

      if (!read_ok || staged_blocks != blk_count) {
        integrity_ok = 0;
        break;
      }

      if (data_pos == j->sb.head) {
        /* No commit marker available — possible torn write. Refuse to
         * apply unauthenticated data. */
        integrity_ok = 0;
        break;
      }

      r = journal_read_block(j, 1 + data_pos, commit_buf);
      if (r != 0) { integrity_ok = 0; break; }

      struct journal_entry_header *commit_hdr =
          (struct journal_entry_header *)commit_buf;
      if (commit_hdr->magic != JOURNAL_MAGIC ||
          commit_hdr->type != JOURNAL_ENTRY_COMMIT ||
          commit_hdr->sequence != hdr->sequence ||
          (commit_hdr->flags & JOURNAL_ENTRY_FLAG_HMAC) == 0 ||
          commit_hdr->checksum != journal_entry_crc32(commit_buf, bs)) {
        integrity_ok = 0;
        break;
      }

      uint8_t expected_tag[JOURNAL_HMAC_TAG_SIZE];
      uint8_t stored_tag[JOURNAL_HMAC_TAG_SIZE];
      journal_extract_commit_tag(commit_buf, stored_tag);

      uint32_t payload_len = staged_blocks * bs;
      journal_compute_hmac(j, hdr->sequence, blk_count, refs_copy,
                           staged_payload, payload_len, expected_tag);

      if (!journal_constant_time_eq(stored_tag, expected_tag,
                                     JOURNAL_HMAC_TAG_SIZE)) {
        integrity_ok = 0;
        break;
      }

      /* Authentic: apply each staged block to its target. */
      for (uint32_t b = 0; b < staged_blocks; b++) {
        if (block_device_write(j->dev, (uint32_t)refs_copy[b].target_block,
                               staged_payload + (size_t)b * bs) != 0) {
          integrity_ok = 0;
          break;
        }
      }
      if (!integrity_ok) break;

      data_pos = (data_pos + 1) % j->sb.block_count;
      pos = data_pos;
    } else {
      pos = (pos + 1) % j->sb.block_count;
    }
  }

  if (integrity_ok) {
    if (journal_flush_dev(j) != 0) {
      integrity_ok = 0;
    } else {
      j->sb.tail = j->sb.head;
      j->sb.sequence++;
      if (journal_persist_sb(j) != 0) {
        integrity_ok = 0;
      }
    }
  }

  if (commit_buf) kfree(commit_buf);
  if (staged_payload) {
    journal_zero_bytes(staged_payload,
                       (size_t)JOURNAL_ENTRY_MAX_BLOCKS * j->dev->block_size);
    kfree(staged_payload);
  }
  kfree(buf);
  j->replaying = 0;
  j->current_sequence = j->sb.sequence;
  return integrity_ok ? 0 : -1;
}

int journal_begin(struct journal *j, struct journal_transaction *txn) {
  if (!j || !txn) return -1;
  txn->journal = j;
  txn->sequence = j->current_sequence++;
  txn->ref_count = 0;
  txn->data_buffer = NULL;
  txn->data_used = 0;
  txn->committed = 0;
  return 0;
}

int journal_log_block(struct journal_transaction *txn, uint64_t target_block,
                      const void *data, uint32_t offset, uint32_t length) {
  if (!txn || !data || txn->ref_count >= JOURNAL_ENTRY_MAX_BLOCKS) return -1;

  struct journal_block_ref *ref = &txn->refs[txn->ref_count];
  ref->target_block = target_block;
  ref->offset = offset;
  ref->length = length;
  txn->ref_count++;

  if (!txn->data_buffer) {
    txn->data_buffer = (uint8_t *)kmalloc(
      JOURNAL_ENTRY_MAX_BLOCKS * txn->journal->dev->block_size);
    if (!txn->data_buffer) return -1;
  }

  uint32_t bs = txn->journal->dev->block_size;
  uint8_t *dst = txn->data_buffer + (txn->ref_count - 1) * bs;
  const uint8_t *src = (const uint8_t *)data;
  uint32_t copy_len = length < bs ? length : bs;
  if (copy_len) journal_copy_bytes(dst, src, copy_len);
  if (copy_len < bs) journal_zero_bytes(dst + copy_len, bs - copy_len);
  txn->data_used += bs;

  return 0;
}

int journal_commit(struct journal_transaction *txn) {
  if (!txn || !txn->journal || txn->committed) return -1;
  struct journal *j = txn->journal;

  uint32_t needed = 1 + txn->ref_count + 1;
  uint32_t used = (j->sb.head >= j->sb.tail)
    ? (j->sb.head - j->sb.tail)
    : (j->sb.block_count - j->sb.tail + j->sb.head);
  uint32_t avail = j->sb.block_count - used - 1;
  if (needed > avail) return -1;

  uint8_t *buf = (uint8_t *)kmalloc(j->dev->block_size);
  if (!buf) return -1;

  journal_zero_bytes(buf, j->dev->block_size);
  struct journal_entry_header *hdr = (struct journal_entry_header *)buf;
  hdr->magic = JOURNAL_MAGIC;
  hdr->type = JOURNAL_ENTRY_WRITE_META;
  hdr->sequence = txn->sequence;
  hdr->block_count = txn->ref_count;
  hdr->data_size = txn->data_used;
  hdr->flags = 0;

  uint8_t *ref_dst = buf + sizeof(struct journal_entry_header);
  if (txn->ref_count > 0) {
    journal_copy_bytes(ref_dst, (const uint8_t *)txn->refs,
                       (size_t)txn->ref_count * sizeof(struct journal_block_ref));
  }

  hdr->checksum = 0u;
  hdr->checksum = journal_entry_crc32(buf, j->dev->block_size);
  uint32_t next_head = j->sb.head;
  if (journal_write_block(j, 1 + next_head, buf) != 0) {
    kfree(buf);
    if (txn->data_buffer) { kfree(txn->data_buffer); txn->data_buffer = NULL; }
    return -1;
  }
  next_head = (next_head + 1) % j->sb.block_count;

  uint32_t bs = j->dev->block_size;
  if (txn->ref_count > 0u) {
    uint32_t tail_room = j->sb.block_count - next_head;
    uint32_t run1 = txn->ref_count < tail_room ? txn->ref_count : tail_room;
    uint32_t run2 = txn->ref_count - run1;
    if (journal_write_blocks(j, 1 + next_head, run1, txn->data_buffer) != 0 ||
        (run2 > 0u &&
         journal_write_blocks(j, 1u, run2, txn->data_buffer + (size_t)run1 * bs) != 0)) {
      kfree(buf);
      if (txn->data_buffer) { kfree(txn->data_buffer); txn->data_buffer = NULL; }
      return -1;
    }
    next_head = (next_head + txn->ref_count) % j->sb.block_count;
  }
  block_device_yield();

  if (journal_flush_dev(j) != 0) {
    kfree(buf);
    if (txn->data_buffer) { kfree(txn->data_buffer); txn->data_buffer = NULL; }
    return -1;
  }
  block_device_yield();

  journal_zero_bytes(buf, j->dev->block_size);
  hdr->magic = JOURNAL_MAGIC;
  hdr->type = JOURNAL_ENTRY_COMMIT;
  hdr->sequence = txn->sequence;
  hdr->block_count = 0;
  hdr->data_size = 0;
  hdr->flags = 0;

  /* If the journal is authenticated, compute HMAC over (sequence,
   * block_count, refs, payload) and embed it in the commit block.
   * Replay verifies this tag before applying any staged write. */
  if (journal_is_authenticated(j)) {
    uint8_t tag[JOURNAL_HMAC_TAG_SIZE];
    const uint8_t *payload = (txn->ref_count > 0) ? txn->data_buffer : NULL;
    uint32_t payload_len = (txn->ref_count > 0)
                               ? (uint32_t)(txn->ref_count * bs)
                               : 0u;
    journal_compute_hmac(j, txn->sequence, txn->ref_count, txn->refs,
                         payload, payload_len, tag);
    hdr->flags |= JOURNAL_ENTRY_FLAG_HMAC;
    journal_copy_bytes(buf + sizeof(struct journal_entry_header), tag,
                       JOURNAL_HMAC_TAG_SIZE);
  }

  hdr->checksum = 0u;
  hdr->checksum = journal_entry_crc32(buf, j->dev->block_size);
  if (journal_write_block(j, 1 + next_head, buf) != 0) {
    kfree(buf);
    if (txn->data_buffer) { kfree(txn->data_buffer); txn->data_buffer = NULL; }
    return -1;
  }
  next_head = (next_head + 1) % j->sb.block_count;
  kfree(buf);

  if (journal_flush_dev(j) != 0) {
    if (txn->data_buffer) { kfree(txn->data_buffer); txn->data_buffer = NULL; }
    return -1;
  }

  const struct journal_superblock saved_sb = j->sb;
  j->sb.head = next_head;
  if (journal_persist_sb(j) != 0) {
    j->sb = saved_sb;
    if (txn->data_buffer) { kfree(txn->data_buffer); txn->data_buffer = NULL; }
    return -1;
  }

  if (txn->data_buffer) { kfree(txn->data_buffer); txn->data_buffer = NULL; }
  txn->committed = 1;
  j->dirty = 1;
  return 0;
}

int journal_abort(struct journal_transaction *txn) {
  if (!txn) return -1;
  if (txn->data_buffer) { kfree(txn->data_buffer); txn->data_buffer = NULL; }
  txn->committed = 0;
  txn->ref_count = 0;
  return 0;
}

int journal_checkpoint_flushed(struct journal *j) {
  if (!j || !j->dirty) return 0;

  const struct journal_superblock previous = j->sb;
  j->sb.tail = j->sb.head;
  j->sb.sequence++;
  int r = journal_persist_sb(j);
  if (r != 0) {
    j->sb = previous;
    return r;
  }

  j->dirty = 0;
  j->current_sequence = j->sb.sequence;
  return 0;
}

int journal_checkpoint(struct journal *j) {
  if (!j || !j->dirty) return 0;
  if (journal_flush_dev(j) != 0) return -1;
  return journal_checkpoint_flushed(j);
}

void journal_stats(struct journal *j, uint32_t *used, uint32_t *free_count) {
  if (!j) { if (used) *used = 0; if (free_count) *free_count = 0; return; }
  uint32_t u = (j->sb.head >= j->sb.tail)
    ? (j->sb.head - j->sb.tail)
    : (j->sb.block_count - j->sb.tail + j->sb.head);
  if (used) *used = u;
  if (free_count) *free_count = j->sb.block_count - u - 1;
}
