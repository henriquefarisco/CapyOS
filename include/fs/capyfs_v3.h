#ifndef CAPYFS_V3_H
#define CAPYFS_V3_H

#include <stddef.h>
#include <stdint.h>

#include "fs/block.h"
#include "fs/capyfs.h"
#include "fs/fsck.h"
#include "fs/vfs.h"

#define CAPYFS_V3_MAGIC         0x33595043u /* 'CPY3' */
#define CAPYFS_V3_AG_MAGIC      0x33474143u /* 'CAG3' */
#define CAPYFS_V3_BTREE_MAGIC   0x33544243u /* 'CBT3' */
#define CAPYFS_V3_DIR_MAGIC     0x33524443u /* 'CDR3' */
#define CAPYFS_V3_REFLINK_MAGIC 0x33524643u /* 'CFR3' */

#define CAPYFS_V3_VERSION       3u
#define CAPYFS_V3_BLOCK_SIZE    4096u
#define CAPYFS_V3_AG_BLOCKS     32768u /* 128 MiB per Allocation Group */
#define CAPYFS_V3_AG_META_BLOCKS 3u    /* AG header + block bmap + reflink table */
#define CAPYFS_V3_INODE_SIZE    256u   /* 16 inodes per 4 KiB block */
#define CAPYFS_V3_INODES_PER_BLOCK 16u
#define CAPYFS_V3_INODE_CHUNK_BLOCKS 4u /* 64 dynamic inodes per chunk */
#define CAPYFS_V3_INODES_PER_CHUNK   64u
#define CAPYFS_V3_MAX_INODE_CHUNKS_PER_AG 128u /* 8,192 dynamic inodes per AG */
#define CAPYFS_V3_MAX_INODES_PER_AG  8192u

#define CAPYFS_V3_INTENT_START          2u
#define CAPYFS_V3_INTENT_BLOCKS_DEFAULT 64u
#define CAPYFS_V3_INTENT_BLOCKS_TINY    8u

#define CAPYFS_V3_ROOT_INO              1ULL
#define CAPYFS_V3_INLINE_MAX            128u
#define CAPYFS_V3_INLINE_EXTENTS        4u
#define CAPYFS_V3_BTREE_FANOUT          126u
#define CAPYFS_V3_MAX_EXTENT_BLOCKS     16u /* 64 KiB authenticated DMA unit */
#define CAPYFS_V3_DIR_SLOTS_PER_BLOCK   50u
#define CAPYFS_V3_DIR_NAME_MAX          60u
#define CAPYFS_V3_REFLINK_MAX_ENTRIES   252u

/* Superblock flags */
#define CAPYFS_V3_SUPER_FLAG_AUTH_MAC   (1u << 0)
#define CAPYFS_V3_SUPER_FLAG_MIGRATED   (1u << 1)

/* Fork encodings */
#define CAPYFS_V3_FORK_INLINE           0u
#define CAPYFS_V3_FORK_EXTENTS          1u
#define CAPYFS_V3_FORK_BTREE            2u

/* Inode & extent flags */
#define CAPYFS_V3_INODE_FLAG_REFLINKED  (1u << 0)
#define CAPYFS_V3_EXTENT_FLAG_SHARED    (1u << 0)

struct capy_super_v3 {
    uint32_t magic;
    uint32_t version;
    uint32_t block_size;
    uint32_t flags;
    uint64_t txg;
    uint64_t block_count;
    uint64_t ag_start;
    uint32_t ag_blocks;
    uint32_t ag_count;
    uint32_t intent_start;
    uint32_t intent_blocks;
    uint64_t root_ino;
    uint64_t inode_capacity;
    uint64_t inodes_used;
    uint64_t blocks_used;
    uint8_t  volume_uuid[16];
    uint8_t  root_tree_mac[16];
    uint32_t crc32c;
    uint32_t compat_flags;
    uint8_t  super_mac[32];
    uint8_t  reserved[352];
} __attribute__((packed));

struct capy_extent_v3 {
    uint64_t logical_block;
    uint64_t phys_block;
    uint32_t block_count;
    uint32_t flags;
    uint8_t  data_mac[8];
} __attribute__((packed));

struct capy_btree_ptr_v3 {
    uint64_t min_logical_block;
    uint64_t child_block;
    uint64_t birth_txg;
    uint8_t  child_mac[8];
} __attribute__((packed));

struct capy_btree_root_v3 {
    uint64_t root_block;
    uint64_t birth_txg;
    uint32_t height;
    uint32_t reserved;
    uint8_t  root_mac[8];
} __attribute__((packed));

struct capy_btree_node_hdr_v3 {
    uint32_t magic;
    uint16_t level;
    uint16_t count;
    uint64_t owner_ino;
    uint64_t birth_txg;
    uint32_t crc32c;
    uint32_t flags;
    uint8_t  node_mac[16];
    uint8_t  reserved[16];
} __attribute__((packed));

struct capy_btree_node_v3 {
    struct capy_btree_node_hdr_v3 hdr;
    union {
        struct capy_extent_v3    extents[CAPYFS_V3_BTREE_FANOUT];
        struct capy_btree_ptr_v3 ptrs[CAPYFS_V3_BTREE_FANOUT];
    } u;
} __attribute__((packed));

struct capy_inode_v3 {
    uint16_t mode;
    uint16_t perm;
    uint32_t links;
    uint32_t uid;
    uint32_t gid;
    uint64_t size;
    uint64_t blocks_allocated;
    uint64_t generation;
    uint64_t ctime_ns;
    uint64_t mtime_ns;
    uint64_t btime_ns;
    uint8_t  fork_type;
    uint8_t  flags;
    uint16_t extent_count;
    uint32_t crc32c;
    uint8_t  inode_mac[16];
    uint8_t  reserved[40];
    uint8_t  fork[CAPYFS_V3_INLINE_MAX];
} __attribute__((packed));

struct capy_ag_header_v3 {
    uint32_t magic;
    uint32_t ag_id;
    uint64_t birth_txg;
    uint32_t span_blocks;
    uint32_t free_blocks;
    uint32_t free_inodes;
    uint32_t inode_chunk_count;
    uint64_t summary_l1[8];
    uint8_t  bmap_mac[16];
    uint8_t  refcnt_mac[16];
    uint32_t crc32c;
    uint32_t flags;
    uint8_t  ag_mac[16];
    uint8_t  reserved_hdr[40];
    uint32_t inode_chunk_blocks[CAPYFS_V3_MAX_INODE_CHUNKS_PER_AG];
    uint64_t inode_alloc_bmap[CAPYFS_V3_MAX_INODE_CHUNKS_PER_AG];
    uint8_t  pad[2368];
} __attribute__((packed));

struct capy_reflink_entry_v3 {
    uint64_t phys_block;
    uint32_t block_count;
    uint32_t refcount;
} __attribute__((packed));

struct capy_reflink_block_v3 {
    uint32_t magic;
    uint32_t entry_count;
    uint64_t birth_txg;
    uint32_t crc32c;
    uint32_t reserved0;
    uint8_t  block_mac[16];
    uint8_t  reserved1[24];
    struct capy_reflink_entry_v3 entries[CAPYFS_V3_REFLINK_MAX_ENTRIES];
} __attribute__((packed));

struct capy_dirent_v3 {
    uint64_t ino;
    uint64_t name_hash;
    uint16_t mode;
    uint8_t  name_len;
    uint8_t  flags;
    char     name[CAPYFS_V3_DIR_NAME_MAX];
} __attribute__((packed));

struct capy_dir_block_hdr_v3 {
    uint32_t magic;
    uint32_t entry_count;
    uint64_t owner_ino;
    uint32_t crc32c;
    uint32_t reserved0;
    uint8_t  block_mac[16];
    uint8_t  hash_fp[CAPYFS_V3_DIR_SLOTS_PER_BLOCK];
    uint8_t  reserved1[6];
} __attribute__((packed));

struct capy_dir_block_v3 {
    struct capy_dir_block_hdr_v3 hdr;
    struct capy_dirent_v3 entries[CAPYFS_V3_DIR_SLOTS_PER_BLOCK];
} __attribute__((packed));

typedef char capy_v3_sz_super[sizeof(struct capy_super_v3) == 512 ? 1 : -1];
typedef char capy_v3_sz_extent[sizeof(struct capy_extent_v3) == 32 ? 1 : -1];
typedef char capy_v3_sz_bptr[sizeof(struct capy_btree_ptr_v3) == 32 ? 1 : -1];
typedef char capy_v3_sz_broot[sizeof(struct capy_btree_root_v3) == 32 ? 1 : -1];
typedef char capy_v3_sz_bnode[sizeof(struct capy_btree_node_v3) == 4096 ? 1 : -1];
typedef char capy_v3_sz_inode[sizeof(struct capy_inode_v3) == 256 ? 1 : -1];
typedef char capy_v3_sz_aghdr[sizeof(struct capy_ag_header_v3) == 4096 ? 1 : -1];
typedef char capy_v3_sz_refblk[sizeof(struct capy_reflink_block_v3) == 4096 ? 1 : -1];
typedef char capy_v3_sz_dirblk[sizeof(struct capy_dir_block_v3) == 4096 ? 1 : -1];

struct capyfs_migrate_report {
    uint64_t dirs_migrated;
    uint64_t files_migrated;
    uint64_t bytes_migrated;
    uint64_t extents_created;
    uint64_t inline_files;
    int      source_untouched_verified;
    int      digest_verified;
};

int capyfs_v3_format(struct block_device *dev, uint64_t block_count,
                     capyfs_progress_cb progress_cb);
int mount_capyfs_v3(struct block_device *dev, struct super_block *sb);
int capyfs_v3_probe_super(struct block_device *dev, struct capy_super_v3 *out_sb);
int capyfs_v3_super_bytes_valid(const uint8_t *block0_or_1,
                                uint64_t visible_blocks);
int capyfs_v3_check_quick(struct block_device *dev,
                          struct capyfs_check_report *out);
const struct file_ops *capyfs_v3_file_ops(void);
int capyfs_v3_free_blocks(const struct inode *inode, uint64_t *available);
int capyfs_v3_is_v3_inode(const struct inode *inode);

/* Bounded-RAM streaming fsck (<= 256 KiB heap regardless of volume size) */
int fsck_v3_check(struct block_device *dev, struct fsck_result *result);
int fsck_v3_repair(struct block_device *dev, struct fsck_result *result);

/* Non-destructive CapyFS v2 -> CapyFS v3 migrator with SHA-256 verification */
int capyfs_migrate_v2_to_v3(struct block_device *src_v2_dev,
                            struct block_device *dst_v3_dev,
                            struct capyfs_migrate_report *out_report);

struct capyfs_v3_extent_cache_stats {
    uint64_t hits;
    uint64_t misses;
    uint64_t prefetches;
    uint64_t invalidations;
};

void capyfs_v3_extent_cache_stats(struct capyfs_v3_extent_cache_stats *out);
void capyfs_v3_extent_cache_reset_stats(void);

#endif /* CAPYFS_V3_H */
