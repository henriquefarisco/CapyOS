#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "auth/session.h"
#include "fs/block.h"
#include "fs/buffer.h"
#include "fs/capyfs_journal_integration.h"
#include "fs/capyfs_v3.h"
#include "fs/fsck.h"
#include "fs/vfs.h"
#include "kernel/log/klog.h"

/* Instrumented allocator to prove bounded <= 256 KiB heap usage during fsck */
static size_t g_live_bytes = 0;
static size_t g_peak_bytes = 0;

struct alloc_hdr {
    size_t size;
    uint64_t guard;
};

void *kalloc(size_t size) {
    struct alloc_hdr *h =
        (struct alloc_hdr *)calloc(1, sizeof(struct alloc_hdr) + size);
    if (!h) return NULL;
    h->size = size;
    h->guard = 0xC0DEC0DEC0DEC0DEULL;
    g_live_bytes += size;
    if (g_live_bytes > g_peak_bytes) g_peak_bytes = g_live_bytes;
    return (void *)(h + 1);
}

void kfree(void *ptr) {
    if (!ptr) return;
    struct alloc_hdr *h = ((struct alloc_hdr *)ptr) - 1;
    assert(h->guard == 0xC0DEC0DEC0DEC0DEULL);
    if (g_live_bytes >= h->size) g_live_bytes -= h->size;
    h->guard = 0ULL;
    free(h);
}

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
};

static int sd_read(void *ctx, uint32_t block, void *buf) {
    struct sparse_disk *d = (struct sparse_disk *)ctx;
    ssize_t got = pread(d->fd, buf, 4096u, (off_t)block * 4096LL);
    if (got < 0) return -1;
    if ((size_t)got < 4096u) memset((uint8_t *)buf + got, 0, 4096u - (size_t)got);
    return 0;
}

static int sd_write(void *ctx, uint32_t block, const void *buf) {
    struct sparse_disk *d = (struct sparse_disk *)ctx;
    return pwrite(d->fd, buf, 4096u, (off_t)block * 4096LL) == 4096 ? 0 : -1;
}

static const struct block_device_ops g_ops = {
    .read_block = sd_read,
    .write_block = sd_write,
};

static uint32_t g_fail_read_block = UINT32_MAX;

static int sd_read_fault(void *ctx, uint32_t block, void *buf) {
    if (block == g_fail_read_block) return -1;
    return sd_read(ctx, block, buf);
}

static FILE *open_unlinked_fsck_temp(void) {
    static unsigned s_seq = 0u;
    char path[128];
    snprintf(path, sizeof(path), "/var/tmp/capyfs-fsck-%ld-%u.img",
             (long)getpid(), ++s_seq);
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd >= 0) {
        (void)unlink(path);
        FILE *fp = fdopen(fd, "w+b");
        if (fp) return fp;
        close(fd);
    }
    return tmpfile();
}

static void verify_repair_aborts_on_incomplete_refs(void) {
    static const uint8_t secret[] = "capyos-v3-repair-io-guard-secret";
    const uint32_t blocks = 32768u;
    struct sparse_disk sd;
    struct block_device dev;
    struct super_block sb = {0};

    FILE *fp = open_unlinked_fsck_temp();
    assert(fp != NULL);
    sd.fd = fileno(fp);
    assert(ftruncate(sd.fd, (off_t)blocks * 4096LL) == 0);

    struct block_device_ops fault_ops = g_ops;
    fault_ops.read_block = sd_read_fault;
    g_fail_read_block = UINT32_MAX;

    memset(&dev, 0, sizeof(dev));
    dev.name = "v3-repair-guard";
    dev.block_size = 4096u;
    dev.block_count = blocks;
    dev.ctx = &sd;
    dev.ops = &fault_ops;

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, blocks, NULL) == 0);
    assert(mount_capyfs_v3(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);

    struct vfs_metadata meta = {0, 0, 0600};
    assert(vfs_create("/durable.bin", VFS_MODE_FILE, &meta) == 0);
    struct file *f = vfs_open("/durable.bin", VFS_OPEN_WRITE);
    assert(f != NULL);
    uint8_t page[4096], bmap_before[4096], bmap_after[4096];
    memset(page, 0x41, sizeof(page));
    assert(vfs_write(f, page, sizeof(page)) == 4096L);
    assert(vfs_fsync(f) == 0);
    assert(vfs_close(f) == 0);

    struct capy_super_v3 disk_sb;
    struct capy_ag_header_v3 ag0;
    assert(capyfs_v3_probe_super(&dev, &disk_sb) == 0);
    assert(sd_read(&sd, (uint32_t)disk_sb.ag_start, &ag0) == 0);
    uint32_t ino_blk = (uint32_t)disk_sb.ag_start + ag0.inode_chunk_blocks[0];
    struct capy_inode_v3 inodes[CAPYFS_V3_INODES_PER_BLOCK];
    assert(sd_read(&sd, ino_blk, inodes) == 0);
    struct capy_extent_v3 ext;
    memcpy(&ext, inodes[1].fork, sizeof(ext));
    uint32_t rel = (uint32_t)(ext.phys_block - disk_sb.ag_start);
    assert(sd_read(&sd, (uint32_t)disk_sb.ag_start + 1u, bmap_before) == 0);
    assert(((bmap_before[rel / 8u] >> (rel % 8u)) & 1u) == 1u);

    /* Inject read error on inode block -> repair MUST fail closed with 0 writes! */
    g_fail_read_block = ino_blk;
    buffer_cache_invalidate(&dev);
    struct fsck_result fres = {0};
    assert(fsck_v3_check(&dev, &fres) == 0 && fres.clean == 0);
    assert(fsck_v3_repair(&dev, &fres) < 0);
    assert(fres.repaired == 0);

    assert(sd_read(&sd, (uint32_t)disk_sb.ag_start + 1u, bmap_after) == 0);
    assert(((bmap_after[rel / 8u] >> (rel % 8u)) & 1u) == 1u);
    assert(memcmp(bmap_before, bmap_after, sizeof(bmap_before)) == 0);

    g_fail_read_block = UINT32_MAX;
    assert(fsck_v3_check(&dev, &fres) == 0 && fres.clean == 1);
    puts("[ok] fsck_v3_repair fails closed on unreadable inode block without freeing live extents");

    struct capy_reflink_block_v3 table;
    uint32_t ref_block = (uint32_t)disk_sb.ag_start + 2u;
    assert(sd_read(&sd, ref_block, &table) == 0);
    table.block_mac[0] ^= 1u;
    assert(sd_write(&sd, ref_block, &table) == 0);
    buffer_cache_invalidate(&dev);
    assert(fsck_v3_repair(&dev, &fres) < 0 && fres.repaired == 0);
    struct capy_super_v3 after;
    assert(capyfs_v3_probe_super(&dev, &after) == 0 && after.txg == disk_sb.txg);
    puts("[ok] repair rejects a corrupt reflink table before publishing a new epoch");

    capyfs_journal_clear_root_secret();
    fclose(fp);
}

static void verify_bounded_fsck_on_gib(uint32_t gib) {
    static const uint8_t secret[] = "capyos-v3-bounded-fsck-secret-77";
    const uint32_t blocks = gib * 262144u;
    struct sparse_disk sd;
    struct block_device dev;
    struct super_block sb;

    FILE *fp = open_unlinked_fsck_temp();
    assert(fp != NULL);
    sd.fd = fileno(fp);
    assert(ftruncate(sd.fd, (off_t)blocks * 4096LL) == 0);

    memset(&dev, 0, sizeof(dev));
    dev.name = "v3-64gib";
    dev.block_size = 4096u;
    dev.block_count = blocks;
    dev.ctx = &sd;
    dev.ops = &g_ops;

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, blocks, NULL) == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);

    struct vfs_metadata meta = {0, 0, 0644};
    assert(vfs_create("/sample.bin", VFS_MODE_FILE, &meta) == 0);
    struct file *f = vfs_open("/sample.bin", VFS_OPEN_WRITE);
    assert(f != NULL);
    uint8_t page[4096];
    memset(page, 0x42, sizeof(page));
    assert(vfs_write(f, page, sizeof(page)) == 4096L);
    assert(vfs_close(f) == 0);

    /* Inject an orphan block bit in the last Allocation Group's block bitmap */
    struct capy_super_v3 sb3;
    assert(capyfs_v3_probe_super(&dev, &sb3) == 0);
    uint32_t target_ag = sb3.ag_count - 1u;
    uint64_t ag_base = sb3.ag_start + (uint64_t)target_ag * sb3.ag_blocks;
    uint8_t bmap[4096];
    assert(sd_read(&sd, (uint32_t)(ag_base + 1ULL), bmap) == 0);
    bmap[10] |= 0x80u; /* mark an unreferenced block as used */
    assert(sd_write(&sd, (uint32_t)(ag_base + 1ULL), bmap) == 0);
    buffer_cache_invalidate(&dev);

    /* Measure peak heap during fsck_check AND fsck_repair! */
    size_t baseline = g_live_bytes;
    g_peak_bytes = baseline;

    struct fsck_result res;
    assert(fsck_check(&dev, &res) == 0);
    assert(res.clean == 0);

    assert(fsck_repair(&dev, &res) == 0);
    assert(res.repaired == 1);

    assert(fsck_check(&dev, &res) == 0);
    assert(res.clean == 1);
    assert(res.orphan_blocks == 0u);

    size_t fsck_delta = g_peak_bytes - baseline;
    printf("[info] %u GiB volume (%u AGs): fsck peak heap = %zu bytes (ceiling 262144)\n",
           gib, sb3.ag_count, fsck_delta);
    assert(fsck_delta <= 256u * 1024u);

    /* Remount and verify /sample.bin still reads cleanly */
    assert(vfs_init() == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);
    uint8_t check[4096] = {0};
    f = vfs_open("/sample.bin", VFS_OPEN_READ);
    assert(f != NULL);
    assert(vfs_read(f, check, sizeof(check)) == 4096L);
    assert(memcmp(check, page, sizeof(page)) == 0);
    assert(vfs_close(f) == 0);

    capyfs_journal_clear_root_secret();
    fclose(fp);
}

int main(void) {
    verify_repair_aborts_on_incomplete_refs();
    verify_bounded_fsck_on_gib(4u);
    verify_bounded_fsck_on_gib(64u);
    puts("[PASS] test_capyfs_v3_bounded_fsck");
    return 0;
}
