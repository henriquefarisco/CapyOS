#ifndef CAPYFS_V3_INTERNAL_H
#define CAPYFS_V3_INTERNAL_H

#include "fs/buffer.h"
#include "fs/capyfs_journal_integration.h"
#include "fs/capyfs_v3.h"
#include "fs/journal.h"
#include "memory/kmem.h"
#include "security/crypt.h"
#include "security/sha256.h"

#define CAPYFS_V3_DEFERRED_FREE_CAP      256u
#define CAPYFS_V3_RECENT_UNCOMMITTED_CAP 64u
#define CAPYFS_V3_COW_RESERVE_BLOCKS     8u

struct capyfs_v3_deferred_ext {
    uint64_t phys_block;
    uint32_t block_count;
    uint32_t pad;
};

struct capyfs_v3_mount {
    struct block_device *dev;
    struct capy_super_v3 super;
    uint8_t k_meta[32];
    uint8_t k_data[32];
    uint8_t k_dir[16];
    int     auth_keyed;
    uint32_t alloc_ag_rotor;
    struct journal intent_jrnl;
    int     intent_ready;
    uint8_t *ag_macs;
    struct capyfs_v3_deferred_ext deferred_frees[CAPYFS_V3_DEFERRED_FREE_CAP];
    uint32_t deferred_free_count;
    struct capyfs_v3_deferred_ext recent_uncommitted[CAPYFS_V3_RECENT_UNCOMMITTED_CAP];
    uint32_t recent_uncommitted_count;
    uint32_t dirty_meta_ops;
    int      allow_reserve;
    volatile int lock;
};

struct capyfs_v3_inode_priv {
    struct capyfs_v3_mount *mnt;
    uint64_t ino;
};

/* Crypto, CRC32C, SipHash-2-4, and Ping-Pong Superblock (capyfs_v3_super.c) */
void     v3_memzero(void *dst, size_t len);
void     v3_memcpy(void *dst, const void *src, size_t len);
int      v3_memcmp_ct(const void *a, const void *b, size_t len);
size_t   v3_strlen(const char *s);
void     v3_strcpy_bounded(char *dst, size_t cap, const char *src);
uint64_t v3_now_ns(void);
uint32_t v3_crc32c(const void *data, size_t len);
uint64_t v3_siphash24(const uint8_t key[16], const void *data, size_t len);
void     v3_derive_keys(const uint8_t volume_uuid[16], uint8_t k_meta[32],
                        uint8_t k_data[32], uint8_t k_dir[16], int *out_keyed);
void     v3_compute_meta_mac16(const struct capyfs_v3_mount *mnt,
                               uint32_t domain, uint64_t id,
                               const void *buf, size_t len, uint8_t out16[16]);
void     v3_compute_data_mac8(const struct capyfs_v3_mount *mnt,
                              uint64_t phys_block, uint32_t block_count,
                              const void *data, uint8_t out8[8]);
int      v3_commit_super(struct capyfs_v3_mount *mnt, int do_flush);
int      v3_refresh_root_tree_mac(struct capyfs_v3_mount *mnt);

/* Allocation Group, Dynamic Inodes & Reflink CoW (capyfs_v3_ag_alloc.c) */
uint64_t v3_ag_base_block(const struct capy_super_v3 *sb, uint32_t ag_id);
uint32_t v3_ag_span_blocks(const struct capy_super_v3 *sb, uint32_t ag_id);
int      v3_ag_read_header(struct capyfs_v3_mount *mnt, uint32_t ag_id,
                           struct capy_ag_header_v3 *out);
int      v3_ag_write_header(struct capyfs_v3_mount *mnt, uint32_t ag_id,
                            struct capy_ag_header_v3 *hdr);
int      v3_alloc_extent(struct capyfs_v3_mount *mnt, uint32_t preferred_ag,
                         uint32_t want_blocks, uint64_t *out_phys,
                         uint32_t *out_got);
int      v3_alloc_extent_min(struct capyfs_v3_mount *mnt, uint32_t preferred_ag,
                             uint32_t min_blocks, uint32_t want_blocks,
                             uint64_t *out_phys, uint32_t *out_got);
int      v3_free_extent(struct capyfs_v3_mount *mnt, uint64_t phys_block,
                        uint32_t block_count);
void     v3_mark_uncommitted_extent(struct capyfs_v3_mount *mnt,
                                    uint64_t phys_block, uint32_t block_count);
int      v3_retire_extent(struct capyfs_v3_mount *mnt, uint64_t ino,
                          struct capy_inode_v3 *inode_if_live,
                          uint64_t phys_block, uint32_t block_count);
int      v3_reflink_inc(struct capyfs_v3_mount *mnt, uint64_t phys_block,
                        uint32_t block_count);
uint32_t v3_reflink_get(struct capyfs_v3_mount *mnt, uint64_t phys_block);
int      v3_alloc_inode(struct capyfs_v3_mount *mnt, uint32_t preferred_ag,
                        uint64_t *out_ino);
int      v3_free_inode(struct capyfs_v3_mount *mnt, uint64_t ino);
int      v3_read_inode(struct capyfs_v3_mount *mnt, uint64_t ino,
                       struct capy_inode_v3 *out);
int      v3_write_inode(struct capyfs_v3_mount *mnt, uint64_t ino,
                        struct capy_inode_v3 *inode);

/* Merkle CoW Extent B+Tree (capyfs_v3_btree.c) */
int      v3_extent_array_find(const struct capy_extent_v3 *arr, uint16_t count,
                              uint64_t logical_blk, uint16_t *out_idx);
int      v3_lookup_extent(struct capyfs_v3_mount *mnt, uint64_t ino,
                          const struct capy_inode_v3 *inode,
                          uint64_t logical_blk,
                          struct capy_extent_v3 *out_ext);
int      v3_lookup_extent_or_next(struct capyfs_v3_mount *mnt, uint64_t ino,
                                   const struct capy_inode_v3 *inode,
                                   uint64_t logical_blk,
                                   struct capy_extent_v3 *out_ext,
                                   uint64_t *out_next_mapped_lblk);
int      v3_upsert_extent(struct capyfs_v3_mount *mnt, uint64_t ino,
                          struct capy_inode_v3 *inode,
                          const struct capy_extent_v3 *ext);
void     v3_btree_free_recursive(struct capyfs_v3_mount *mnt, uint64_t ino,
                                 uint64_t blk, uint16_t level,
                                 const uint8_t expect_mac8[8]);
int      v3_btree_clone_recursive(struct capyfs_v3_mount *mnt,
                                  uint64_t src_ino, uint64_t src_blk,
                                  uint16_t level, const uint8_t src_mac8[8],
                                  uint64_t dst_ino, struct capy_inode_v3 *dst);

/* Extents, Inline Data, Merkle B+Tree & CoW Clone (capyfs_v3_extents.c) */
int      v3_inode_read_bytes(struct capyfs_v3_mount *mnt, uint64_t ino,
                             const struct capy_inode_v3 *inode,
                             uint64_t offset, void *dst, size_t len,
                             size_t *out_read);
int      v3_inode_write_bytes(struct capyfs_v3_mount *mnt, uint64_t ino,
                              struct capy_inode_v3 *inode,
                              uint64_t offset, const void *src, size_t len,
                              size_t *out_written);
int      v3_inode_truncate(struct capyfs_v3_mount *mnt, uint64_t ino,
                           struct capy_inode_v3 *inode, uint64_t new_size);
int      v3_inode_free_all_blocks(struct capyfs_v3_mount *mnt, uint64_t ino,
                                  struct capy_inode_v3 *inode);
int      v3_inode_clone_fork(struct capyfs_v3_mount *mnt,
                             uint64_t src_ino, struct capy_inode_v3 *src,
                             uint64_t dst_ino, struct capy_inode_v3 *dst);

/* Verified Extent LRU Cache & Adaptive Read-Ahead (capyfs_v3_readahead.c) */
int      v3_extent_cache_lookup(const struct capyfs_v3_mount *mnt,
                                const struct capy_extent_v3 *ext,
                                uint8_t *out_buf);
void     v3_extent_cache_store(const struct capyfs_v3_mount *mnt,
                               const struct capy_extent_v3 *ext,
                               const uint8_t *verified_buf);
void     v3_extent_cache_invalidate_range(const struct capyfs_v3_mount *mnt,
                                          uint64_t phys_block,
                                          uint32_t block_count);
void     v3_extent_cache_invalidate_mount(const struct capyfs_v3_mount *mnt);
void     v3_extent_cache_maybe_prefetch(struct capyfs_v3_mount *mnt,
                                        uint64_t ino,
                                        const struct capy_inode_v3 *inode,
                                        const struct capy_extent_v3 *current_ext);

/* Keyed SipHash-2-4 Directory Operations (capyfs_v3_dir_htree.c) */
int      v3_dir_lookup(struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                       const struct capy_inode_v3 *dir_inode,
                       const char *name, struct capy_dirent_v3 *out_ent);
int      v3_dir_add(struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                    struct capy_inode_v3 *dir_inode, const char *name,
                    uint64_t child_ino, uint16_t child_mode);
int      v3_dir_remove(struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                       struct capy_inode_v3 *dir_inode, const char *name,
                       struct capy_dirent_v3 *out_removed);
int      v3_dir_iterate(struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                        const struct capy_inode_v3 *dir_inode,
                        vfs_iter_cb cb, void *ctx);
int      v3_dir_is_empty(struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                         const struct capy_inode_v3 *dir_inode);

/* Intent Log & Epoch Commit (capyfs_v3_intent_tx.c) */
int      v3_intent_open_or_format(struct capyfs_v3_mount *mnt, int first_format);
int      v3_tx_sync(struct capyfs_v3_mount *mnt, int flush_device);
int      v3_tx_needs_pace(const struct capyfs_v3_mount *mnt);
int      v3_tx_maybe_pace(struct capyfs_v3_mount *mnt, uint64_t live_ino,
                          struct capy_inode_v3 *live_inode);
void     v3_rollback_uncommitted(struct capyfs_v3_mount *mnt);
int      v3_refresh_root_tree_mac(struct capyfs_v3_mount *mnt);
struct inode *v3_alloc_vfs_inode(struct super_block *sb,
                                 struct capyfs_v3_mount *mnt, uint64_t ino,
                                 const struct capy_inode_v3 *disk);

#endif /* CAPYFS_V3_INTERNAL_H */
