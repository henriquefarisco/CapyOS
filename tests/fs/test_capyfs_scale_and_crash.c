#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "auth/session.h"
#include "fs/block.h"
#include "fs/buffer.h"
#include "fs/capyfs.h"
#include "fs/capyfs_journal_integration.h"
#include "fs/capyfs_v3.h"
#include "fs/fsck.h"
#include "fs/journal.h"
#include "fs/vfs.h"
#include "kernel/log/klog.h"

void *kalloc(size_t size) { return calloc(1, size); }
void kfree(void *ptr) { free(ptr); }
struct session_context *session_active(void) { return NULL; }
const struct user_record *session_user(const struct session_context *ctx) {
    (void)ctx;
    return NULL;
}
void klog(int level, const char *msg) {
    (void)level;
    (void)msg;
}
void klog_hex(int level, const char *msg, uint64_t n) {
    (void)level;
    (void)msg;
    (void)n;
}

struct sparse_disk {
    int fd;
    uint64_t writes;
    uint64_t flushes;
};

static int sparse_read(void *ctx, uint32_t block, void *buf) {
    struct sparse_disk *d = (struct sparse_disk *)ctx;
    off_t off = (off_t)block * (off_t)CAPYFS_BLOCK_SIZE;
    ssize_t got = pread(d->fd, buf, CAPYFS_BLOCK_SIZE, off);
    if (got < 0) return -1;
    if ((size_t)got < CAPYFS_BLOCK_SIZE) {
        memset((uint8_t *)buf + got, 0, CAPYFS_BLOCK_SIZE - (size_t)got);
    }
    return 0;
}

static int sparse_write(void *ctx, uint32_t block, const void *buf) {
    struct sparse_disk *d = (struct sparse_disk *)ctx;
    off_t off = (off_t)block * (off_t)CAPYFS_BLOCK_SIZE;
    d->writes++;
    return pwrite(d->fd, buf, CAPYFS_BLOCK_SIZE, off) == CAPYFS_BLOCK_SIZE ? 0 : -1;
}

static int sparse_flush(void *ctx) {
    struct sparse_disk *d = (struct sparse_disk *)ctx;
    d->flushes++;
    return 0;
}

static const struct block_device_ops g_sparse_ops = {
    .read_block = sparse_read,
    .write_block = sparse_write,
    .flush = sparse_flush,
};

static FILE *open_sparse_dev(struct sparse_disk *sd, struct block_device *dev,
                             uint32_t blocks, const char *name) {
    FILE *fp = tmpfile();
    assert(fp != NULL);
    memset(sd, 0, sizeof(*sd));
    sd->fd = fileno(fp);
    assert(ftruncate(sd->fd, (off_t)blocks * (off_t)CAPYFS_BLOCK_SIZE) == 0);
    memset(dev, 0, sizeof(*dev));
    dev->name = name;
    dev->block_size = CAPYFS_BLOCK_SIZE;
    dev->block_count = blocks;
    dev->ctx = sd;
    dev->ops = &g_sparse_ops;
    return fp;
}

static void test_large_volumes_first_mount(void) {
    static const uint32_t gib_cases[] = {2u, 4u, 8u};
    static const uint32_t inode_cases[] = {128u, 4096u};
    static const uint8_t secret[] = "capyos-scale-root-secret-key-01!";

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));

    for (size_t gi = 0; gi < sizeof(gib_cases) / sizeof(gib_cases[0]); ++gi) {
        for (size_t ii = 0; ii < sizeof(inode_cases) / sizeof(inode_cases[0]); ++ii) {
            uint32_t gib = gib_cases[gi];
            uint32_t inodes = inode_cases[ii];
            uint32_t blocks = gib * 262144u;
            struct sparse_disk sd;
            struct block_device dev;
            struct capyfs_check_report rep;
            struct fsck_result fsck_res;
            struct super_block sb;
            FILE *fp = open_sparse_dev(&sd, &dev, blocks, "scale-gib");

            buffer_cache_init();
            assert(vfs_init() == 0);
            assert(capyfs_format(&dev, inodes, blocks, NULL) == 0);

            memset(&rep, 0, sizeof(rep));
            assert(capyfs_check(&dev, &rep) == 0);
            assert(rep.result == CAPYFS_CHECK_OK);

            uint64_t writes_before = sd.writes;
            memset(&sb, 0, sizeof(sb));
            assert(mount_capyfs(&dev, &sb) == 0);
            assert(vfs_mount_root(&sb) == 0);
            assert(sd.writes > writes_before);
            assert(capyfs_journal_last_recovery_cause() == CAPYFS_JOURNAL_RECOVERY_FORMAT);

            buffer_cache_sync(&dev);
            buffer_cache_invalidate(&dev);

            memset(&rep, 0, sizeof(rep));
            assert(capyfs_check(&dev, &rep) == 0);
            assert(rep.result == CAPYFS_CHECK_OK);

            memset(&fsck_res, 0, sizeof(fsck_res));
            assert(fsck_check(&dev, &fsck_res) == 0);
            assert(fsck_res.clean == 1);

            struct vfs_metadata meta = {0, 0, 0644};
            assert(vfs_create("/probe.bin", VFS_MODE_FILE, &meta) == 0);
            struct file *f = vfs_open("/probe.bin", VFS_OPEN_WRITE);
            assert(f != NULL);
            const char msg[] = "capyfs-scale-ok";
            assert(vfs_write(f, msg, sizeof(msg)) == (long)sizeof(msg));
            assert(vfs_close(f) == 0);
            assert(buffer_cache_sync(&dev) == 0);

            /* Second mount must observe clean journal (NONE) and preserve data */
            assert(vfs_init() == 0);
            memset(&sb, 0, sizeof(sb));
            assert(mount_capyfs(&dev, &sb) == 0);
            assert(vfs_mount_root(&sb) == 0);
            assert(capyfs_journal_last_recovery_cause() == CAPYFS_JOURNAL_RECOVERY_NONE);

            char readback[32] = {0};
            f = vfs_open("/probe.bin", VFS_OPEN_READ);
            assert(f != NULL);
            assert(vfs_read(f, readback, sizeof(msg)) == (long)sizeof(msg));
            assert(memcmp(readback, msg, sizeof(msg)) == 0);
            assert(vfs_close(f) == 0);

            memset(&rep, 0, sizeof(rep));
            assert(capyfs_check(&dev, &rep) == 0);
            assert(rep.result == CAPYFS_CHECK_OK);

            capyfs_journal_release_slot(&dev);
            fclose(fp);
        }
    }

    capyfs_journal_clear_root_secret();
    puts("[ok] 2 GiB, 4 GiB, and 8 GiB volumes format, initialize journal, remount, and pass capyfs_check + fsck");
}

static void test_legacy_unreserved_4gib_mount_preserves_metadata(void) {
    const uint32_t blocks = 4u * 262144u; /* 4 GiB = 1,048,576 blocks */
    const uint32_t inodes = 128u;
    struct sparse_disk sd;
    struct block_device dev;
    struct capyfs_check_report rep;
    struct fsck_result fsck_res;
    struct super_block sb;
    uint8_t blk[CAPYFS_BLOCK_SIZE];
    FILE *fp = open_sparse_dev(&sd, &dev, blocks, "legacy-4gib");

    /* Construct legacy unreserved 4 GiB layout (bmap=1..32, imap=33, inodes=34..36, data_start=37) */
    struct capy_super legacy_sb;
    memset(&legacy_sb, 0, sizeof(legacy_sb));
    legacy_sb.magic = CAPYFS_MAGIC;
    legacy_sb.version = CAPYFS_VERSION;
    legacy_sb.block_size = CAPYFS_BLOCK_SIZE;
    legacy_sb.block_count = blocks;
    legacy_sb.inode_count = inodes;
    legacy_sb.bmap_start = 1u;
    legacy_sb.imap_start = 33u;
    legacy_sb.inode_start = 34u;
    legacy_sb.data_start = 37u;

    memset(blk, 0, sizeof(blk));
    memcpy(blk, &legacy_sb, sizeof(legacy_sb));
    assert(sparse_write(&sd, 0u, blk) == 0);

    /* Mark blocks 0..36 reserved in bmap_start (block 1..2) */
    memset(blk, 0, sizeof(blk));
    for (uint32_t b = 0; b < 37u; ++b) {
        blk[b / 8u] |= (uint8_t)(1u << (b % 8u));
    }
    assert(sparse_write(&sd, 1u, blk) == 0);

    /* Mark root inode 0 allocated in imap (block 33) and write root inode in block 34 */
    memset(blk, 0, sizeof(blk));
    blk[0] = 0x01u;
    assert(sparse_write(&sd, 33u, blk) == 0);

    struct capy_inode_disk root;
    memset(&root, 0, sizeof(root));
    root.mode = VFS_MODE_DIR;
    root.links = 1;
    root.perm = 0755;
    memset(blk, 0, sizeof(blk));
    memcpy(blk, &root, sizeof(root));
    assert(sparse_write(&sd, 34u, blk) == 0);

    buffer_cache_init();
    assert(vfs_init() == 0);
    uint64_t writes_before = sd.writes;
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(sd.writes == writes_before); /* Must NOT overwrite metadata with journal! */

    memset(&rep, 0, sizeof(rep));
    assert(capyfs_check(&dev, &rep) == 0);
    assert(rep.result == CAPYFS_CHECK_OK);

    memset(&fsck_res, 0, sizeof(fsck_res));
    assert(fsck_check(&dev, &fsck_res) == 0);
    assert(fsck_res.clean == 1);

    capyfs_journal_release_slot(&dev);
    fclose(fp);
    puts("[ok] legacy unreserved 4 GiB v2 volume mounts safely without overwriting bitmaps");
}

static void test_enospc_exhaustion_and_clean_recovery(void) {
    /* 96 blocks total -> meta_end=4 + 32 journal = data_start 36 -> 60 data blocks */
    const uint32_t blocks = 96u;
    const uint32_t inodes = 16u;
    struct sparse_disk sd;
    struct block_device dev;
    struct super_block sb;
    struct fsck_result fsck_res;
    uint8_t page[CAPYFS_BLOCK_SIZE];
    FILE *fp = open_sparse_dev(&sd, &dev, blocks, "enospc-dev");

    memset(page, 0x5Au, sizeof(page));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_format(&dev, inodes, blocks, NULL) == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);

    struct vfs_metadata meta = {0, 0, 0600};
    /* 1) Exhaust inodes (root is ino 0 -> 15 creatable files) */
    char name[32];
    int created = 0;
    for (int i = 0; i < 24; ++i) {
        snprintf(name, sizeof(name), "/ino_%d", i);
        if (vfs_create(name, VFS_MODE_FILE, &meta) == 0) {
            created++;
        }
    }
    assert(created == 15);
    assert(buffer_cache_sync(&dev) == 0);
    buffer_cache_invalidate(&dev);
    memset(&fsck_res, 0, sizeof(fsck_res));
    assert(fsck_check(&dev, &fsck_res) == 0);
    assert(fsck_res.clean == 1 && fsck_res.orphan_inodes == 0 && fsck_res.orphan_blocks == 0);

    /* Free most inodes so we can test block exhaustion across direct & indirect boundaries */
    for (int i = 1; i < created; ++i) {
        snprintf(name, sizeof(name), "/ino_%d", i);
        assert(vfs_unlink(name) == 0);
    }

    /* Leave exactly 13 free blocks before writing /indirect_edge so block 12 allocates
     * indirect_block on the very last free block and fails data allocation -> must unwind! */
    assert(vfs_create("/filler", VFS_MODE_FILE, &meta) == 0);
    assert(vfs_create("/edge", VFS_MODE_FILE, &meta) == 0);

    /* Directory block used 1 block -> 59 blocks free. Write 46 blocks into /filler (12 direct + 1 indirect + 34 data = 47 blocks) -> 12+1=13 blocks left! */
    struct file *ff = vfs_open("/filler", VFS_OPEN_WRITE);
    assert(ff != NULL);
    for (int b = 0; b < 46; ++b) {
        assert(vfs_write(ff, page, sizeof(page)) == (long)sizeof(page));
    }
    assert(vfs_close(ff) == 0);

    /* Now exactly 12 blocks + 1 block = 12 blocks left! Wait: 60 data blocks - 1 (root dir) - 47 (/filler) = 12 blocks left!
     * Let's unlink /filler and write 45 blocks (12 direct + 1 indirect + 33 = 46 blocks) -> 60 - 1 - 46 = 13 blocks left! */
    assert(vfs_unlink("/filler") == 0);
    assert(vfs_create("/filler2", VFS_MODE_FILE, &meta) == 0);
    ff = vfs_open("/filler2", VFS_OPEN_WRITE);
    assert(ff != NULL);
    for (int b = 0; b < 45; ++b) {
        assert(vfs_write(ff, page, sizeof(page)) == (long)sizeof(page));
    }
    assert(vfs_close(ff) == 0);

    /* /edge writes 12 direct blocks (leaving 1 block free), then attempts block 12 (needs indirect + data = 2 blocks -> ENOSPC rollback!) */
    struct file *fe = vfs_open("/edge", VFS_OPEN_WRITE);
    assert(fe != NULL);
    for (int b = 0; b < 12; ++b) {
        assert(vfs_write(fe, page, sizeof(page)) == (long)sizeof(page));
    }
    assert(vfs_write(fe, page, sizeof(page)) == 0); /* ENOSPC on first indirect slot! */
    assert(vfs_close(fe) == 0);

    /* Consume the remaining 1 free block with a 1-block file, then force directory growth ENOSPC */
    assert(vfs_create("/lastblk", VFS_MODE_FILE, &meta) == 0);
    struct file *fl = vfs_open("/lastblk", VFS_OPEN_WRITE);
    assert(fl != NULL);
    assert(vfs_write(fl, page, sizeof(page)) == (long)sizeof(page));
    assert(vfs_write(fl, page, sizeof(page)) == 0);
    assert(vfs_close(fl) == 0);

    assert(buffer_cache_sync(&dev) == 0);
    buffer_cache_invalidate(&dev);

    memset(&fsck_res, 0, sizeof(fsck_res));
    assert(fsck_check(&dev, &fsck_res) == 0);
    assert(fsck_res.clean == 1);
    assert(fsck_res.orphan_blocks == 0);
    assert(fsck_res.orphan_inodes == 0);

    /* Delete /filler2 and verify writes succeed again */
    assert(vfs_unlink("/filler2") == 0);
    fe = vfs_open("/edge", VFS_OPEN_WRITE);
    assert(fe != NULL);
    fe->position = 12u * CAPYFS_BLOCK_SIZE;
    assert(vfs_write(fe, page, sizeof(page)) == (long)sizeof(page));
    assert(vfs_close(fe) == 0);
    assert(buffer_cache_sync(&dev) == 0);
    buffer_cache_invalidate(&dev);

    memset(&fsck_res, 0, sizeof(fsck_res));
    assert(fsck_check(&dev, &fsck_res) == 0);
    assert(fsck_res.clean == 1);

    capyfs_journal_release_slot(&dev);
    fclose(fp);
    puts("[ok] ENOSPC across inode/direct/indirect boundaries leaves zero orphans and recovers cleanly");
}

static void test_crash_wal_replay_before_root_load_and_tamper_failclosed(void) {
    static const uint8_t secret[] = "capyos-crash-wal-hmac-secret-99!";
    const uint32_t blocks = 256u;
    const uint32_t inodes = 64u;
    struct sparse_disk sd;
    struct block_device dev;
    struct super_block sb;
    struct capyfs_check_report rep;
    struct fsck_result fsck_res;
    FILE *fp = open_sparse_dev(&sd, &dev, blocks, "crash-wal");

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_format(&dev, inodes, blocks, NULL) == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);

    /* Snapshot old root inode table block BEFORE creating /survived.txt */
    uint8_t super_blk[CAPYFS_BLOCK_SIZE];
    assert(sparse_read(&sd, 0u, super_blk) == 0);
    struct capy_super csuper = *(const struct capy_super *)super_blk;
    uint8_t stale_inode_blk[CAPYFS_BLOCK_SIZE];
    assert(sparse_read(&sd, csuper.inode_start, stale_inode_blk) == 0);

    struct vfs_metadata meta = {0, 0, 0644};
    assert(vfs_create("/survived.txt", VFS_MODE_FILE, &meta) == 0);
    assert(buffer_cache_sync(&dev) == 0);

    uint8_t committed_inode_blk[CAPYFS_BLOCK_SIZE];
    assert(sparse_read(&sd, csuper.inode_start, committed_inode_blk) == 0);

    /* Log committed_inode_blk into the WAL, then overwrite on-disk inode_start with stale_inode_blk
     * to simulate power loss after WAL commit and BEFORE home-location write of root inode! */
    assert(capyfs_journal_write_metadata(&dev, csuper.inode_start,
                                         committed_inode_blk, CAPYFS_BLOCK_SIZE) == 0);
    assert(sparse_write(&sd, csuper.inode_start, stale_inode_blk) == 0);
    capyfs_journal_release_slot(&dev);

    /* Cold mount: mount_capyfs MUST replay WAL BEFORE reading root inode 0! */
    buffer_cache_init();
    assert(vfs_init() == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);
    assert(capyfs_journal_last_recovery_cause() == CAPYFS_JOURNAL_RECOVERY_WAL_REPLAY);

    struct vfs_stat st;
    assert(vfs_stat_path("/survived.txt", &st) == 0);

    memset(&rep, 0, sizeof(rep));
    assert(capyfs_check(&dev, &rep) == 0 && rep.result == CAPYFS_CHECK_OK);
    memset(&fsck_res, 0, sizeof(fsck_res));
    assert(fsck_check(&dev, &fsck_res) == 0 && fsck_res.clean == 1);

    /* Now stage another WAL commit and tamper 1 bit in the journal ring -> mount_capyfs MUST fail closed! */
    assert(capyfs_journal_write_metadata(&dev, csuper.inode_start,
                                         committed_inode_blk, CAPYFS_BLOCK_SIZE) == 0);
    uint32_t jrnl_start = csuper.data_start - CAPYFS_JOURNAL_RESERVED_BLOCKS;
    uint8_t j_sb_raw[CAPYFS_BLOCK_SIZE];
    assert(sparse_read(&sd, jrnl_start, j_sb_raw) == 0);
    const struct journal_superblock *jsb = (const struct journal_superblock *)j_sb_raw;
    uint32_t entry_blk = jrnl_start + 1u + jsb->tail;
    uint8_t tampered[CAPYFS_BLOCK_SIZE];
    assert(sparse_read(&sd, entry_blk, tampered) == 0);
    tampered[CAPYFS_BLOCK_SIZE - 1u] ^= 0x01u;
    assert(sparse_write(&sd, entry_blk, tampered) == 0);
    capyfs_journal_release_slot(&dev);

    buffer_cache_init();
    assert(vfs_init() == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) < 0);
    assert(capyfs_journal_last_recovery_cause() == CAPYFS_JOURNAL_RECOVERY_WAL_REPLAY_FAILED);

    capyfs_journal_clear_root_secret();
    fclose(fp);
    puts("[ok] WAL crash replay runs before root inode load and tampered WAL fails closed");
}

struct crash_sweep_disk {
    uint8_t *image;
    uint8_t *frozen;
    uint32_t blocks;
    uint32_t write_count;
    uint32_t fail_on_write;
    int froze;
};

static int cs_read(void *ctx, uint32_t block, void *buf) {
    struct crash_sweep_disk *d = (struct crash_sweep_disk *)ctx;
    if (!d || block >= d->blocks) return -1;
    const uint8_t *src = d->froze ? d->frozen : d->image;
    memcpy(buf, src + (size_t)block * CAPYFS_V3_BLOCK_SIZE, CAPYFS_V3_BLOCK_SIZE);
    return 0;
}

static int cs_write(void *ctx, uint32_t block, const void *buf) {
    struct crash_sweep_disk *d = (struct crash_sweep_disk *)ctx;
    if (!d || block >= d->blocks) return -1;
    d->write_count++;
    if (d->froze) return -1;
    if (d->fail_on_write != 0u && d->write_count >= d->fail_on_write) {
        if (!d->froze) {
            memcpy(d->frozen, d->image, (size_t)d->blocks * CAPYFS_V3_BLOCK_SIZE);
            d->froze = 1;
        }
        return -1;
    }
    memcpy(d->image + (size_t)block * CAPYFS_V3_BLOCK_SIZE, buf, CAPYFS_V3_BLOCK_SIZE);
    return 0;
}

static int cs_flush(void *ctx) {
    struct crash_sweep_disk *d = (struct crash_sweep_disk *)ctx;
    if (d && d->froze) return -1;
    return 0;
}

static const struct block_device_ops g_cs_ops = {
    .read_block = cs_read,
    .write_block = cs_write,
    .flush = cs_flush,
};

static void test_v3_wal_pin_resists_eviction_pressure(void) {
    static const uint8_t secret[] = "capyos-v3-wal-pin-eviction-key!!";
    const uint32_t blocks = 1024u; /* 4 MiB RAM disk */
    size_t img_bytes = (size_t)blocks * CAPYFS_V3_BLOCK_SIZE;
    struct crash_sweep_disk cs = {0};
    cs.image = (uint8_t *)calloc(1u, img_bytes);
    cs.frozen = (uint8_t *)calloc(1u, img_bytes);
    assert(cs.image && cs.frozen);
    cs.blocks = blocks;

    struct block_device dev = {0};
    dev.name = "v3-evict-ram";
    dev.block_size = CAPYFS_V3_BLOCK_SIZE;
    dev.block_count = blocks;
    dev.ctx = &cs;
    dev.ops = &g_cs_ops;

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, blocks, NULL) == 0);

    struct super_block sb = {0};
    assert(mount_capyfs_v3(&dev, &sb) == 0 && vfs_mount_root(&sb) == 0);

    struct vfs_metadata meta = {0, 0, 0600};
    assert(vfs_create("/baseline.bin", VFS_MODE_FILE, &meta) == 0);
    struct file *f = vfs_open("/baseline.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
    assert(f != NULL);
    uint8_t orig[8192], upd[8192], rbuf[8192];
    memset(orig, 0xA5, sizeof(orig));
    memset(upd, 0x5A, sizeof(upd));
    assert(vfs_write(f, orig, sizeof(orig)) == (long)sizeof(orig));
    assert(vfs_fsync(f) == 0);

    struct capy_super_v3 sb_base = {0};
    assert(capyfs_v3_probe_super(&dev, &sb_base) == 0);

    /* Mutate /baseline.bin WITHOUT fsync, then apply background writeback + read cache pressure */
    assert(vfs_seek(f, 0ULL) == 0);
    assert(vfs_write(f, upd, sizeof(upd)) == (long)sizeof(upd));
    uint32_t writes_before_pressure = cs.write_count;
    (void)buffer_cache_writeback_pass(&dev, BUFFER_CACHE_MAX);
    uint8_t scratch[CAPYFS_V3_BLOCK_SIZE];
    for (uint32_t b = 128u; b < 320u; ++b) {
        assert(buffer_cache_readahead(&dev, b, 1u) <= 1u);
        (void)cs_read(&cs, b, scratch);
    }
    assert(cs.write_count == writes_before_pressure);

    /* Simulate sudden power loss before commit -> remount must restore generation T */
    buffer_cache_invalidate(&dev);
    assert(vfs_init() == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs_v3(&dev, &sb) == 0 && vfs_mount_root(&sb) == 0);

    struct capy_super_v3 sb_remount = {0};
    assert(capyfs_v3_probe_super(&dev, &sb_remount) == 0);
    assert(sb_remount.txg == sb_base.txg);

    f = vfs_open("/baseline.bin", VFS_OPEN_READ);
    assert(f && vfs_read(f, rbuf, sizeof(rbuf)) == (long)sizeof(rbuf));
    assert(memcmp(rbuf, orig, sizeof(orig)) == 0);
    assert(vfs_close(f) == 0);

    struct fsck_result fres = {0};
    assert(fsck_v3_check(&dev, &fres) == 0 && fres.clean == 1);
    capyfs_journal_clear_root_secret();
    free(cs.image);
    free(cs.frozen);
    puts("[ok] CapyFS v3 WAL-pinned metadata resists background writeback & LRU eviction pressure");
}

static void test_v3_exhaustive_write_step_crash_sweep(void) {
    static const uint8_t secret[] = "capyos-v3-exhaustive-crash-key!!";
    const uint32_t blocks = 1024u;
    size_t img_bytes = (size_t)blocks * CAPYFS_V3_BLOCK_SIZE;
    uint8_t *base_img = (uint8_t *)calloc(1u, img_bytes);
    uint8_t *work_img = (uint8_t *)calloc(1u, img_bytes);
    uint8_t *frozen_img = (uint8_t *)calloc(1u, img_bytes);
    assert(base_img && work_img && frozen_img);

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));

    /* 1. Build clean generation-T baseline with overwrite target + CoW reflink clone */
    struct crash_sweep_disk cs = {
        .image = base_img, .frozen = frozen_img, .blocks = blocks
    };
    struct block_device dev = {
        .name = "v3-crash-sweep",
        .block_size = CAPYFS_V3_BLOCK_SIZE,
        .block_count = blocks,
        .ctx = &cs,
        .ops = &g_cs_ops,
    };
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, blocks, NULL) == 0);

    struct super_block sb = {0};
    assert(mount_capyfs_v3(&dev, &sb) == 0 && vfs_mount_root(&sb) == 0);

    struct vfs_metadata dmeta = {0, 0, 0755};
    struct vfs_metadata meta = {0, 0, 0600};
    assert(vfs_create("/box", VFS_MODE_DIR, &dmeta) == 0);
    assert(vfs_create("/box/live.bin", VFS_MODE_FILE, &meta) == 0);

    uint8_t old_data[8192], new_data[8192], rbuf[8192];
    memset(old_data, 'A', sizeof(old_data));
    memset(new_data, 'B', sizeof(new_data));

    struct file *f = vfs_open("/box/live.bin", VFS_OPEN_WRITE);
    assert(f && vfs_write(f, old_data, sizeof(old_data)) == (long)sizeof(old_data));
    assert(vfs_fsync(f) == 0);
    assert(vfs_close(f) == 0);
    assert(vfs_clonefile("/box/live.bin", "/box/clone.bin") == 0);

    struct capy_super_v3 base_super = {0};
    assert(capyfs_v3_probe_super(&dev, &base_super) == 0);

    /* 2. Dry run on a clone of base_img to measure exact write count of overwrite + fsync */
    memcpy(work_img, base_img, img_bytes);
    cs.image = work_img;
    cs.write_count = 0u;
    cs.fail_on_write = 0u;
    cs.froze = 0;
    buffer_cache_invalidate(&dev);
    assert(vfs_init() == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs_v3(&dev, &sb) == 0 && vfs_mount_root(&sb) == 0);

    f = vfs_open("/box/live.bin", VFS_OPEN_WRITE);
    assert(f != NULL);
    cs.write_count = 0u;
    assert(vfs_write(f, new_data, sizeof(new_data)) == (long)sizeof(new_data));
    assert(vfs_fsync(f) == 0);
    uint32_t total_writes = cs.write_count;
    assert(total_writes >= 10u);

    /* 3. Inject crash at EVERY write step 1..total_writes and verify T or T+1 atomicity */
    int transitioned_to_next = 0;
    for (uint32_t step = 1u; step <= total_writes + 1u; ++step) {
        memcpy(work_img, base_img, img_bytes);
        cs.image = work_img;
        cs.frozen = frozen_img;
        cs.write_count = 0u;
        cs.fail_on_write = (step <= total_writes) ? step : 0u;
        cs.froze = 0;

        buffer_cache_invalidate(&dev);
        assert(vfs_init() == 0);
        memset(&sb, 0, sizeof(sb));
        assert(mount_capyfs_v3(&dev, &sb) == 0 && vfs_mount_root(&sb) == 0);

        f = vfs_open("/box/live.bin", VFS_OPEN_WRITE);
        assert(f != NULL);
        cs.write_count = 0u;
        long wrc = vfs_write(f, new_data, sizeof(new_data));
        if (wrc == (long)sizeof(new_data)) {
            int frc = vfs_fsync(f);
            if (step <= total_writes) assert(frc != 0);
            else assert(frc == 0);
        }

        /* Mount the raw crashed snapshot on a clean device with writes enabled for replay */
        if (cs.froze) {
            memcpy(work_img, frozen_img, img_bytes);
        }
        cs.fail_on_write = 0u;
        cs.froze = 0;
        buffer_cache_invalidate(&dev);
        assert(vfs_init() == 0);
        memset(&sb, 0, sizeof(sb));
        assert(mount_capyfs_v3(&dev, &sb) == 0);
        assert(vfs_mount_root(&sb) == 0);

        struct capy_super_v3 remount_sb = {0};
        assert(capyfs_v3_probe_super(&dev, &remount_sb) == 0);

        struct file *rf = vfs_open("/box/live.bin", VFS_OPEN_READ);
        assert(rf && vfs_read(rf, rbuf, sizeof(rbuf)) == (long)sizeof(rbuf));
        assert(vfs_close(rf) == 0);

        if (memcmp(rbuf, old_data, sizeof(old_data)) == 0) {
            assert(!transitioned_to_next);
            assert(remount_sb.txg == base_super.txg);
        } else {
            assert(memcmp(rbuf, new_data, sizeof(new_data)) == 0);
            assert(remount_sb.txg == base_super.txg + 1ULL);
            transitioned_to_next = 1;
        }

        /* Reflink clone MUST stay intact with old_data in every step */
        rf = vfs_open("/box/clone.bin", VFS_OPEN_READ);
        assert(rf && vfs_read(rf, rbuf, sizeof(rbuf)) == (long)sizeof(rbuf));
        assert(memcmp(rbuf, old_data, sizeof(old_data)) == 0);
        assert(vfs_close(rf) == 0);

        struct fsck_result fres = {0};
        assert(fsck_v3_check(&dev, &fres) == 0 && fres.clean == 1);
    }
    assert(transitioned_to_next == 1);

    capyfs_journal_clear_root_secret();
    free(base_img);
    free(work_img);
    free(frozen_img);
    printf("[ok] exhaustive CapyFS v3 crash sweep (%u write steps) proved T / T+1 atomicity\n",
           total_writes);
}

struct perf_ram_disk {
    uint8_t *image;
    uint32_t blocks;
    uint32_t run_writes;
    uint32_t flushes;
};

static uint32_t g_perf_yield_count = 0u;
static void perf_yield_hook(void) { g_perf_yield_count++; }

static int perf_read(void *ctx, uint32_t block, void *buf) {
    struct perf_ram_disk *d = (struct perf_ram_disk *)ctx;
    if (!d || block >= d->blocks) return -1;
    memcpy(buf, d->image + (size_t)block * CAPYFS_V3_BLOCK_SIZE, CAPYFS_V3_BLOCK_SIZE);
    return 0;
}

static int perf_write(void *ctx, uint32_t block, const void *buf) {
    struct perf_ram_disk *d = (struct perf_ram_disk *)ctx;
    if (!d || block >= d->blocks) return -1;
    memcpy(d->image + (size_t)block * CAPYFS_V3_BLOCK_SIZE, buf, CAPYFS_V3_BLOCK_SIZE);
    return 0;
}

static enum block_io_error_class perf_read_run(void *ctx, uint32_t first,
                                               uint32_t count, void *buf) {
    for (uint32_t i = 0; i < count; ++i) {
        if (perf_read(ctx, first + i, (uint8_t *)buf + (size_t)i * CAPYFS_V3_BLOCK_SIZE) != 0)
            return BLOCK_IO_ERR_PERMANENT;
    }
    return BLOCK_IO_OK;
}

static enum block_io_error_class perf_write_run(void *ctx, uint32_t first,
                                                uint32_t count, const void *buf) {
    struct perf_ram_disk *d = (struct perf_ram_disk *)ctx;
    d->run_writes++;
    for (uint32_t i = 0; i < count; ++i) {
        if (perf_write(ctx, first + i, (const uint8_t *)buf + (size_t)i * CAPYFS_V3_BLOCK_SIZE) != 0)
            return BLOCK_IO_ERR_PERMANENT;
    }
    return BLOCK_IO_OK;
}

static int perf_flush(void *ctx) {
    struct perf_ram_disk *d = (struct perf_ram_disk *)ctx;
    d->flushes++;
    return 0;
}

static const struct block_device_ops g_perf_ops = {
    .read_block = perf_read,
    .write_block = perf_write,
    .flush = perf_flush,
    .read_run_ex = perf_read_run,
    .read_run_max = 16u,
    .write_run_ex = perf_write_run,
    .write_run_max = 16u,
};

static void test_coalesced_sync_wal_flush_budget_and_yield_hook(void) {
    static const uint8_t secret[] = "capyos-v3-coalesced-wal-perfkey!";
    const uint32_t blocks = 4096u; /* 16 MiB */
    struct perf_ram_disk pd = {0};
    pd.blocks = blocks;
    pd.image = (uint8_t *)calloc((size_t)blocks, CAPYFS_V3_BLOCK_SIZE);
    assert(pd.image != NULL);

    struct block_device dev = {
        .name = "v3-perf-ram",
        .block_size = CAPYFS_V3_BLOCK_SIZE,
        .block_count = blocks,
        .ctx = &pd,
        .ops = &g_perf_ops,
    };
    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, blocks, NULL) == 0);

    struct super_block sb = {0};
    assert(mount_capyfs_v3(&dev, &sb) == 0 && vfs_mount_root(&sb) == 0);

    g_perf_yield_count = 0u;
    block_device_set_yield_hook(perf_yield_hook);

    struct vfs_metadata meta = {0, 0, 0600};
    assert(vfs_create("/stream.bin", VFS_MODE_FILE, &meta) == 0);
    struct file *f = vfs_open("/stream.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
    assert(f != NULL);

    uint8_t *buf = (uint8_t *)malloc(65536u);
    assert(buf != NULL);
    for (uint32_t c = 0; c < 160u; ++c) {
        memset(buf, (int)(0x20u + (c & 0x3Fu)), 65536u);
        assert(vfs_write(f, buf, 65536u) == 65536L);
    }
    pd.run_writes = 0u;
    pd.flushes = 0u;
    assert(vfs_fsync(f) == 0);
    assert(pd.flushes <= 5u && pd.run_writes > 0u && g_perf_yield_count > 0u);
    uint32_t saved_flushes = pd.flushes;

    /* Partial overwrite + truncate + sparse-hole-into-existing-extent check
     * exercising v3_lookup_extent_or_next() cleanly within 16 MiB capacity. */
    assert(vfs_seek(f, 2500u * 4096u) == 0);
    memset(buf, 0xEE, 12u * 4096u);
    assert(vfs_write(f, buf, 12u * 4096u) == 12L * 4096L);
    assert(vfs_close(f) == 0);
    assert(vfs_truncate("/stream.bin", 2500u * 4096u) == 0);

    f = vfs_open("/stream.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
    assert(f && vfs_seek(f, 2500u * 4096u) == 0);
    memset(buf, 0x77, 65536u);
    assert(vfs_write(f, buf, 65536u) == 65536L);
    assert(vfs_seek(f, 2700u * 4096u) == 0);
    memset(buf, 0xAA, 16384u);
    assert(vfs_write(f, buf, 16384u) == 16384L);
    assert(vfs_seek(f, 2696u * 4096u) == 0);
    memset(buf, 0x55, 65536u);
    assert(vfs_write(f, buf, 65536u) == 65536L && vfs_close(f) == 0);

    uint8_t check_hole[4096];
    f = vfs_open("/stream.bin", VFS_OPEN_READ);
    assert(f && vfs_seek(f, 2500u * 4096u) == 0);
    assert(vfs_read(f, check_hole, sizeof(check_hole)) == 4096L);
    for (size_t i = 0; i < sizeof(check_hole); ++i) assert(check_hole[i] == 0x77u);
    assert(vfs_seek(f, 2696u * 4096u) == 0);
    assert(vfs_read(f, check_hole, sizeof(check_hole)) == 4096L);
    for (size_t i = 0; i < sizeof(check_hole); ++i) assert(check_hole[i] == 0x55u);
    assert(vfs_seek(f, 2700u * 4096u) == 0);
    assert(vfs_read(f, check_hole, sizeof(check_hole)) == 4096L);
    for (size_t i = 0; i < sizeof(check_hole); ++i) assert(check_hole[i] == 0x55u);
    assert(vfs_close(f) == 0);

    block_device_set_yield_hook(NULL);
    free(buf);

    struct fsck_result fres = {0};
    assert(fsck_v3_check(&dev, &fres) == 0 && fres.clean == 1);
    capyfs_journal_clear_root_secret();
    free(pd.image);
    printf("[ok] coalesced WAL/cache sync (flushes/epoch=%u <= 5, yield_calls=%u) verified\n",
           saved_flushes, g_perf_yield_count);
}

int main(void) {
    test_large_volumes_first_mount();
    test_legacy_unreserved_4gib_mount_preserves_metadata();
    test_enospc_exhaustion_and_clean_recovery();
    test_crash_wal_replay_before_root_load_and_tamper_failclosed();
    test_v3_wal_pin_resists_eviction_pressure();
    test_v3_exhaustive_write_step_crash_sweep();
    test_coalesced_sync_wal_flush_budget_and_yield_hook();
    puts("[PASS] test_capyfs_scale_and_crash");
    return 0;
}
