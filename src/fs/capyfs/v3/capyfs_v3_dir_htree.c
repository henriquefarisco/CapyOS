#include "internal/capyfs_v3_internal.h"

#define V3_DOM_DIR 8u

static uint8_t dir_hash_fp(uint64_t h) {
    uint8_t fp = (uint8_t)(h >> 56);
    return fp == 0u ? 1u : fp;
}

static int dir_names_eq(const char *a, uint8_t a_len, const char *b, size_t b_len) {
    if ((size_t)a_len != b_len) return 0;
    for (size_t i = 0; i < b_len; ++i) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static void dir_seal_block(const struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                           uint64_t dir_blk_idx, struct capy_dir_block_v3 *db) {
    db->hdr.magic = CAPYFS_V3_DIR_MAGIC;
    db->hdr.owner_ino = dir_ino;
    db->hdr.crc32c = 0u;
    v3_memzero(db->hdr.block_mac, 16u);
    db->hdr.crc32c = v3_crc32c(db, sizeof(*db));
    v3_compute_meta_mac16(mnt, V3_DOM_DIR, (dir_ino << 20) ^ dir_blk_idx,
                          db, sizeof(*db), db->hdr.block_mac);
}

static int dir_verify_block(const struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                            uint64_t dir_blk_idx, struct capy_dir_block_v3 *db) {
    if (db->hdr.magic != CAPYFS_V3_DIR_MAGIC || db->hdr.owner_ino != dir_ino ||
        db->hdr.entry_count > CAPYFS_V3_DIR_SLOTS_PER_BLOCK) {
        return -1;
    }
    uint32_t saved_crc = db->hdr.crc32c;
    uint8_t saved_mac[16];
    v3_memcpy(saved_mac, db->hdr.block_mac, 16u);
    db->hdr.crc32c = 0u;
    v3_memzero(db->hdr.block_mac, 16u);
    uint32_t calc_crc = v3_crc32c(db, sizeof(*db));
    db->hdr.crc32c = calc_crc;
    if (calc_crc != saved_crc) return -1;

    uint8_t expect_mac[16];
    v3_compute_meta_mac16(mnt, V3_DOM_DIR, (dir_ino << 20) ^ dir_blk_idx,
                          db, sizeof(*db), expect_mac);
    v3_memcpy(db->hdr.block_mac, saved_mac, 16u);
    return v3_memcmp_ct(expect_mac, saved_mac, 16u) == 0 ? 0 : -1;
}

int v3_dir_lookup(struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                  const struct capy_inode_v3 *dir_inode, const char *name,
                  struct capy_dirent_v3 *out_ent) {
    if (!mnt || !dir_inode || !name) return -1;
    size_t nlen = v3_strlen(name);
    if (nlen == 0u || nlen >= CAPYFS_V3_DIR_NAME_MAX) return -1;

    uint64_t h = v3_siphash24(mnt->k_dir, name, nlen);
    uint8_t fp = dir_hash_fp(h);
    uint64_t num_blocks = dir_inode->size / CAPYFS_V3_BLOCK_SIZE;
    if (num_blocks == 0ULL) return -1;

    struct capy_dir_block_v3 *db =
        (struct capy_dir_block_v3 *)kalloc(sizeof(*db));
    if (!db) return -1;

    for (uint64_t b = 0; b < num_blocks; ++b) {
        size_t got = 0u;
        if (v3_inode_read_bytes(mnt, dir_ino, dir_inode,
                                b * CAPYFS_V3_BLOCK_SIZE, db, sizeof(*db),
                                &got) != 0 ||
            got != sizeof(*db) ||
            dir_verify_block(mnt, dir_ino, b, db) != 0) {
            kfree(db);
            return -1;
        }
        for (uint32_t s = 0; s < CAPYFS_V3_DIR_SLOTS_PER_BLOCK; ++s) {
            if (db->hdr.hash_fp[s] != fp) continue;
            const struct capy_dirent_v3 *ent = &db->entries[s];
            if (ent->ino != 0ULL && ent->name_hash == h &&
                dir_names_eq(ent->name, ent->name_len, name, nlen)) {
                if (out_ent) *out_ent = *ent;
                kfree(db);
                return 0;
            }
        }
    }
    kfree(db);
    return -1;
}

int v3_dir_add(struct capyfs_v3_mount *mnt, uint64_t dir_ino,
               struct capy_inode_v3 *dir_inode, const char *name,
               uint64_t child_ino, uint16_t child_mode) {
    if (!mnt || !dir_inode || !name || child_ino == 0ULL) return -1;
    size_t nlen = v3_strlen(name);
    if (nlen == 0u || nlen >= CAPYFS_V3_DIR_NAME_MAX) return -1;
    if (v3_dir_lookup(mnt, dir_ino, dir_inode, name, NULL) == 0) return -1;

    uint64_t h = v3_siphash24(mnt->k_dir, name, nlen);
    uint8_t fp = dir_hash_fp(h);
    uint64_t num_blocks = dir_inode->size / CAPYFS_V3_BLOCK_SIZE;

    struct capy_dir_block_v3 *db =
        (struct capy_dir_block_v3 *)kalloc(sizeof(*db));
    if (!db) return -1;

    for (uint64_t b = 0; b < num_blocks; ++b) {
        size_t got = 0u;
        if (v3_inode_read_bytes(mnt, dir_ino, dir_inode,
                                b * CAPYFS_V3_BLOCK_SIZE, db, sizeof(*db),
                                &got) != 0 ||
            got != sizeof(*db) ||
            dir_verify_block(mnt, dir_ino, b, db) != 0) {
            kfree(db);
            return -1;
        }
        if (db->hdr.entry_count >= CAPYFS_V3_DIR_SLOTS_PER_BLOCK) continue;
        for (uint32_t s = 0; s < CAPYFS_V3_DIR_SLOTS_PER_BLOCK; ++s) {
            if (db->entries[s].ino == 0ULL) {
                v3_memzero(&db->entries[s], sizeof(db->entries[s]));
                db->entries[s].ino = child_ino;
                db->entries[s].name_hash = h;
                db->entries[s].mode = child_mode;
                db->entries[s].name_len = (uint8_t)nlen;
                v3_strcpy_bounded(db->entries[s].name, CAPYFS_V3_DIR_NAME_MAX, name);
                db->hdr.hash_fp[s] = fp;
                db->hdr.entry_count++;
                dir_seal_block(mnt, dir_ino, b, db);
                size_t wr = 0u;
                int rc = v3_inode_write_bytes(mnt, dir_ino, dir_inode,
                                              b * CAPYFS_V3_BLOCK_SIZE, db,
                                              sizeof(*db), &wr);
                kfree(db);
                return (rc == 0 && wr == sizeof(*db))
                           ? v3_write_inode(mnt, dir_ino, dir_inode)
                           : -1;
            }
        }
    }

    /* Append a new SipHash-indexed directory block */
    v3_memzero(db, sizeof(*db));
    db->entries[0].ino = child_ino;
    db->entries[0].name_hash = h;
    db->entries[0].mode = child_mode;
    db->entries[0].name_len = (uint8_t)nlen;
    v3_strcpy_bounded(db->entries[0].name, CAPYFS_V3_DIR_NAME_MAX, name);
    db->hdr.hash_fp[0] = fp;
    db->hdr.entry_count = 1u;
    dir_seal_block(mnt, dir_ino, num_blocks, db);

    size_t wr = 0u;
    int rc = v3_inode_write_bytes(mnt, dir_ino, dir_inode,
                                  num_blocks * CAPYFS_V3_BLOCK_SIZE, db,
                                  sizeof(*db), &wr);
    kfree(db);
    if (rc != 0 || wr != sizeof(*db)) return -1;
    return v3_write_inode(mnt, dir_ino, dir_inode);
}

int v3_dir_remove(struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                  struct capy_inode_v3 *dir_inode, const char *name,
                  struct capy_dirent_v3 *out_removed) {
    if (!mnt || !dir_inode || !name) return -1;
    size_t nlen = v3_strlen(name);
    if (nlen == 0u || nlen >= CAPYFS_V3_DIR_NAME_MAX) return -1;

    uint64_t h = v3_siphash24(mnt->k_dir, name, nlen);
    uint8_t fp = dir_hash_fp(h);
    uint64_t num_blocks = dir_inode->size / CAPYFS_V3_BLOCK_SIZE;

    struct capy_dir_block_v3 *db =
        (struct capy_dir_block_v3 *)kalloc(sizeof(*db));
    if (!db) return -1;

    for (uint64_t b = 0; b < num_blocks; ++b) {
        size_t got = 0u;
        if (v3_inode_read_bytes(mnt, dir_ino, dir_inode,
                                b * CAPYFS_V3_BLOCK_SIZE, db, sizeof(*db),
                                &got) != 0 ||
            got != sizeof(*db) ||
            dir_verify_block(mnt, dir_ino, b, db) != 0) {
            kfree(db);
            return -1;
        }
        for (uint32_t s = 0; s < CAPYFS_V3_DIR_SLOTS_PER_BLOCK; ++s) {
            if (db->hdr.hash_fp[s] != fp) continue;
            struct capy_dirent_v3 *ent = &db->entries[s];
            if (ent->ino != 0ULL && ent->name_hash == h &&
                dir_names_eq(ent->name, ent->name_len, name, nlen)) {
                if (out_removed) *out_removed = *ent;
                v3_memzero(ent, sizeof(*ent));
                db->hdr.hash_fp[s] = 0u;
                if (db->hdr.entry_count > 0u) db->hdr.entry_count--;
                dir_seal_block(mnt, dir_ino, b, db);
                size_t wr = 0u;
                int rc = v3_inode_write_bytes(mnt, dir_ino, dir_inode,
                                              b * CAPYFS_V3_BLOCK_SIZE, db,
                                              sizeof(*db), &wr);
                kfree(db);
                return (rc == 0 && wr == sizeof(*db))
                           ? v3_write_inode(mnt, dir_ino, dir_inode)
                           : -1;
            }
        }
    }
    kfree(db);
    return -1;
}

int v3_dir_iterate(struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                   const struct capy_inode_v3 *dir_inode, vfs_iter_cb cb,
                   void *ctx) {
    if (!mnt || !dir_inode || !cb) return -1;
    uint64_t num_blocks = dir_inode->size / CAPYFS_V3_BLOCK_SIZE;
    if (num_blocks == 0ULL) return 0;

    struct capy_dir_block_v3 *db =
        (struct capy_dir_block_v3 *)kalloc(sizeof(*db));
    if (!db) return -1;

    for (uint64_t b = 0; b < num_blocks; ++b) {
        size_t got = 0u;
        if (v3_inode_read_bytes(mnt, dir_ino, dir_inode,
                                b * CAPYFS_V3_BLOCK_SIZE, db, sizeof(*db),
                                &got) != 0 ||
            got != sizeof(*db) ||
            dir_verify_block(mnt, dir_ino, b, db) != 0) {
            kfree(db);
            return -1;
        }
        for (uint32_t s = 0; s < CAPYFS_V3_DIR_SLOTS_PER_BLOCK; ++s) {
            const struct capy_dirent_v3 *ent = &db->entries[s];
            if (ent->ino == 0ULL || ent->name[0] == '\0') continue;
            if (cb(ent->name, ent->mode, ctx) != 0) {
                kfree(db);
                return 0;
            }
        }
    }
    kfree(db);
    return 0;
}

int v3_dir_is_empty(struct capyfs_v3_mount *mnt, uint64_t dir_ino,
                    const struct capy_inode_v3 *dir_inode) {
    if (!mnt || !dir_inode) return -1;
    uint64_t num_blocks = dir_inode->size / CAPYFS_V3_BLOCK_SIZE;
    if (num_blocks == 0ULL) return 1;

    struct capy_dir_block_v3 *db =
        (struct capy_dir_block_v3 *)kalloc(sizeof(*db));
    if (!db) return -1;

    for (uint64_t b = 0; b < num_blocks; ++b) {
        size_t got = 0u;
        if (v3_inode_read_bytes(mnt, dir_ino, dir_inode,
                                b * CAPYFS_V3_BLOCK_SIZE, db, sizeof(*db),
                                &got) != 0 ||
            got != sizeof(*db) ||
            dir_verify_block(mnt, dir_ino, b, db) != 0) {
            kfree(db);
            return -1;
        }
        if (db->hdr.entry_count > 0u) {
            kfree(db);
            return 0;
        }
    }
    kfree(db);
    return 1;
}
