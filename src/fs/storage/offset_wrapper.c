#include "fs/block.h"
#include "kernel/log/klog.h"
#include "memory/kmem.h"

struct offset_ctx {
    struct block_device_ops ops;
    struct block_device *lower;
    uint32_t start;
    uint32_t count;
};

/* Slice 3E.4.C (2026-05-25) — local `dbg_putc`/`dbg_puts`/`dbg_hex32`
 * removed; the read/write failure traces now go through
 * `klog_hex(KLOG_WARN, ...)`. Each emit becomes two structured
 * entries (relative block + absolute block) so downstream parsers
 * can correlate offsets without parsing a single chained line. */

static int off_read(void *ctx, uint32_t block_no, void *buffer){
    struct offset_ctx *c = (struct offset_ctx *)ctx;
    if (block_no >= c->count) return -1;
    if (block_device_read(c->lower, c->start + block_no, buffer) != 0) {
        klog_hex(KLOG_WARN, "[off] read fail blk=", (uint64_t)block_no);
        klog_hex(KLOG_WARN, "[off] read fail abs=",
                 (uint64_t)(c->start + block_no));
        return -1;
    }
    return 0;
}

static enum block_io_error_class off_read_run(void *opaque, uint32_t first,
                                             uint32_t count, void *buffer) {
    const struct offset_ctx *ctx = opaque;
    if (first >= ctx->count || count > ctx->count - first)
        return BLOCK_IO_ERR_PERMANENT;
    return block_device_read_run(ctx->lower, ctx->start + first, count, buffer) == 0
               ? BLOCK_IO_OK : BLOCK_IO_ERR_PERMANENT;
}

static int off_write(void *ctx, uint32_t block_no, const void *buffer){
    struct offset_ctx *c = (struct offset_ctx *)ctx;
    if (block_no >= c->count) return -1;
    if (block_device_write(c->lower, c->start + block_no, buffer) != 0) {
        klog_hex(KLOG_WARN, "[off] write fail blk=", (uint64_t)block_no);
        klog_hex(KLOG_WARN, "[off] write fail abs=",
                 (uint64_t)(c->start + block_no));
        return -1;
    }
    return 0;
}

static enum block_io_error_class off_write_run(void *opaque, uint32_t first,
                                               uint32_t count, const void *buffer) {
    const struct offset_ctx *ctx = opaque;
    if (first >= ctx->count || count > ctx->count - first)
        return BLOCK_IO_ERR_PERMANENT;
    return block_device_write_run(ctx->lower, ctx->start + first, count, buffer) == 0
               ? BLOCK_IO_OK : BLOCK_IO_ERR_PERMANENT;
}

static int off_backing(void *opaque, struct block_backing *out) {
    struct offset_ctx *ctx = opaque;
    if (!ctx->lower->ops || !ctx->lower->ops->backing ||
        ctx->lower->ops->backing(ctx->lower->ctx, out)) return -1;
    uint64_t shift = (uint64_t)ctx->start * ctx->lower->block_size;
    if (UINT64_MAX - out->offset < shift) return -1;
    out->offset += shift;
    return 0;
}

static enum block_io_error_class off_flush_ex(void *ctx) {
    struct offset_ctx *c = (struct offset_ctx *)ctx;
    return c && c->lower ? block_device_flush_once_ex(c->lower)
                         : BLOCK_IO_ERR_PERMANENT;
}

static const struct block_device_ops off_ops = {
    .read_block = off_read,
    .write_block = off_write,
};

static const struct block_device_ops off_flush_ops = {
    .read_block = off_read,
    .write_block = off_write,
    .flush_ex = off_flush_ex,
};

struct block_device *block_offset_wrap(struct block_device *lower, uint32_t start_lba, uint32_t lba_count){
    if (!lower || lba_count == 0) return NULL;
    if (start_lba >= lower->block_count) return NULL;
    if (lba_count > lower->block_count - start_lba) return NULL;
    struct block_device *dev = (struct block_device *)kalloc(sizeof(struct block_device));
    struct offset_ctx *ctx = (struct offset_ctx *)kalloc(sizeof(struct offset_ctx));
    if (!dev || !ctx){ if (dev) kfree(dev); if (ctx) kfree(ctx); return NULL; }
    ctx->lower = lower;
    ctx->start = start_lba;
    ctx->count = lba_count;
    dev->name = "offset";
    dev->block_size = lower->block_size;
    dev->block_count = lba_count;
    dev->ctx = ctx;
    ctx->ops = block_device_supports_flush(lower) ? off_flush_ops : off_ops;
    ctx->ops.backing = off_backing;
    if (lower->ops && lower->ops->read_run_ex) {
        ctx->ops.read_run_ex = off_read_run;
        ctx->ops.read_run_max = lower->ops->read_run_max;
    }
    if (lower->ops && lower->ops->write_run_ex) {
        ctx->ops.write_run_ex = off_write_run;
        ctx->ops.write_run_max = lower->ops->write_run_max;
    }
    dev->ops = &ctx->ops;
    return dev;
}
