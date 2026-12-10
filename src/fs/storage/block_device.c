#include "fs/block.h"

#include <stddef.h>

#include "drivers/storage/block_error.h"
#ifndef UNIT_TEST
#include "kernel/scheduler.h"
#include "kernel/task.h"
#endif

static block_io_yield_fn g_block_io_yield_hook = NULL;

void block_device_set_yield_hook(block_io_yield_fn fn) {
    g_block_io_yield_hook = fn;
}

void block_device_yield(void) {
    if (g_block_io_yield_hook) {
        g_block_io_yield_hook();
        return;
    }
#ifndef UNIT_TEST
    if (scheduler_running() && task_current() && !scheduler_preempt_disabled()) {
        task_yield();
    }
#endif
}

/* Slice 3E.2.B — retry budgets per class. The numbers come from
 * docs/architecture/etapa-3-slice-3e-plan.md §3.Slice 3E.2.B. */
#define BLOCK_RETRY_BUDGET_TRANSIENT 3
#define BLOCK_RETRY_BUDGET_TIMEOUT 1

static enum block_io_error_class block_call_read(struct block_device *dev,
                                                 uint32_t block_no,
                                                 void *buffer, uint32_t count) {
    if (count > 1)
        return dev->ops->read_run_ex(dev->ctx, block_no, count, buffer);
    if (dev->ops->read_block_ex) {
        return dev->ops->read_block_ex(dev->ctx, block_no, buffer);
    }
    if (!dev->ops->read_block) {
        return BLOCK_IO_ERR_PERMANENT;
    }
    /* Legacy driver: cannot distinguish; non-zero is permanent. */
    return dev->ops->read_block(dev->ctx, block_no, buffer) == 0
               ? BLOCK_IO_OK
               : BLOCK_IO_ERR_PERMANENT;
}

static enum block_io_error_class block_call_write(struct block_device *dev,
                                                  uint32_t block_no,
                                                  const void *buffer,
                                                  uint32_t count) {
    if (count > 1) {
        return dev->ops->write_run_ex(dev->ctx, block_no, count, buffer);
    }
    if (dev->ops->write_block_ex) {
        return dev->ops->write_block_ex(dev->ctx, block_no, buffer);
    }
    if (!dev->ops->write_block) {
        return BLOCK_IO_ERR_PERMANENT;
    }
    return dev->ops->write_block(dev->ctx, block_no, buffer) == 0
               ? BLOCK_IO_OK
               : BLOCK_IO_ERR_PERMANENT;
}

enum block_io_error_class block_device_flush_once_ex(struct block_device *dev) {
    if (!dev || !dev->ops) {
        return BLOCK_IO_ERR_PERMANENT;
    }
    if (dev->ops->flush_ex) {
        return dev->ops->flush_ex(dev->ctx);
    }
    if (!dev->ops->flush) {
        return BLOCK_IO_ERR_PERMANENT;
    }
    return dev->ops->flush(dev->ctx) == 0 ? BLOCK_IO_OK
                                          : BLOCK_IO_ERR_PERMANENT;
}

/* Apply the unified retry policy. `is_write` selects which of the
 * two buffer slots is active; we keep the policy code flat (instead
 * of templating via callbacks) because the call sites are exactly
 * two and the policy is easier to audit this way. */
static enum block_io_error_class block_retry_loop(struct block_device *dev,
                                                  enum block_io_error_class cls,
                                                  int is_write,
                                                  uint32_t block_no,
                                                  uint32_t count,
                                                  void *buf_rw,
                                                  const void *buf_ro) {
    int budget_transient = BLOCK_RETRY_BUDGET_TRANSIENT;
    int budget_timeout = BLOCK_RETRY_BUDGET_TIMEOUT;
    int reset_attempted = 0;
    while (block_io_should_retry(cls)) {
        if (cls == BLOCK_IO_ERR_TIMEOUT) {
            if (budget_timeout <= 0) {
                return cls;
            }
            budget_timeout--;
            /* Try to recover via driver reset before the single
             * permitted retry. If the driver has no reset path or
             * the reset itself fails, surface the timeout as
             * permanent so the caller does not loop forever. */
            if (!dev->ops->reset || reset_attempted ||
                dev->ops->reset(dev->ctx) != 0) {
                return BLOCK_IO_ERR_PERMANENT;
            }
            reset_attempted = 1;
        } else { /* TRANSIENT */
            if (budget_transient <= 0) {
                return cls;
            }
            budget_transient--;
        }
        cls = is_write ? block_call_write(dev, block_no, buf_ro, count)
                       : block_call_read(dev, block_no, buf_rw, count);
    }
    return cls;
}

enum block_io_error_class block_device_read_ex(struct block_device *dev,
                                               uint32_t block_no,
                                               void *buffer) {
    enum block_io_error_class cls;
    if (!dev || !dev->ops || !buffer) {
        return BLOCK_IO_ERR_PERMANENT;
    }
    if (block_no >= dev->block_count) {
        return BLOCK_IO_ERR_PERMANENT;
    }
    cls = block_call_read(dev, block_no, buffer, 1);
    return block_retry_loop(dev, cls, /*is_write=*/0, block_no, 1, buffer, NULL);
}

enum block_io_error_class block_device_write_ex(struct block_device *dev,
                                                uint32_t block_no,
                                                const void *buffer) {
    enum block_io_error_class cls;
    if (!dev || !dev->ops || !buffer) {
        return BLOCK_IO_ERR_PERMANENT;
    }
    if (block_no >= dev->block_count) {
        return BLOCK_IO_ERR_PERMANENT;
    }
    cls = block_call_write(dev, block_no, buffer, 1);
    return block_retry_loop(dev, cls, /*is_write=*/1, block_no, 1, NULL, buffer);
}

int block_device_supports_flush(const struct block_device *dev) {
    return dev && dev->ops && (dev->ops->flush_ex || dev->ops->flush);
}

enum block_io_error_class block_device_flush_ex(struct block_device *dev) {
    enum block_io_error_class cls;
    int budget = BLOCK_RETRY_BUDGET_TRANSIENT;
    if (!block_device_supports_flush(dev)) {
        return BLOCK_IO_ERR_PERMANENT;
    }
    cls = block_device_flush_once_ex(dev);
    while (cls == BLOCK_IO_ERR_TRANSIENT && budget-- > 0) {
        cls = block_device_flush_once_ex(dev);
    }
    return cls;
}

int block_device_flush(struct block_device *dev) {
    return block_device_flush_ex(dev) == BLOCK_IO_OK ? 0 : -1;
}

int block_device_read(struct block_device *dev, uint32_t block_no, void *buffer) {
    if (!dev || !dev->ops) {
        return -1;
    }
    /* Legacy ABI fast-path: drivers that did not opt in to the
     * extended dispatch keep their original 0/-1 behaviour with no
     * retry overhead. Drivers that DO expose read_block_ex go
     * through the unified retry policy. */
    if (!dev->ops->read_block_ex) {
        if (!dev->ops->read_block || block_no >= dev->block_count) {
            return -1;
        }
        return dev->ops->read_block(dev->ctx, block_no, buffer);
    }
    return block_device_read_ex(dev, block_no, buffer) == BLOCK_IO_OK ? 0 : -1;
}

int block_device_read_run(struct block_device *dev, uint32_t first,
                          uint32_t count, void *buffer) {
    if (!dev || !dev->ops || !buffer || !dev->block_size || !count ||
        first >= dev->block_count || count > dev->block_count - first ||
        count > SIZE_MAX / dev->block_size)
        return -1;
    uint8_t *output = buffer;
    if (count > 1 && dev->ops->read_run_ex && count <= dev->ops->read_run_max) {
        const enum block_io_error_class result = block_call_read(dev, first, output, count);
        return block_retry_loop(dev, result, 0, first, count, output, NULL) == BLOCK_IO_OK ? 0 : -1;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (block_device_read(dev, first + i, output + (size_t)i * dev->block_size) != 0)
            return -1;
    }
    return 0;
}

int block_device_write(struct block_device *dev, uint32_t block_no, const void *buffer) {
    if (!dev || !dev->ops) {
        return -1;
    }
    if (!dev->ops->write_block_ex) {
        if (!dev->ops->write_block || block_no >= dev->block_count) {
            return -1;
        }
        return dev->ops->write_block(dev->ctx, block_no, buffer);
    }
    return block_device_write_ex(dev, block_no, buffer) == BLOCK_IO_OK ? 0 : -1;
}

int block_device_write_run(struct block_device *dev, uint32_t first,
                           uint32_t count, const void *buffer) {
    if (!dev || !dev->ops || !buffer || !dev->block_size || !count ||
        first >= dev->block_count || count > dev->block_count - first ||
        count > SIZE_MAX / dev->block_size)
        return -1;
    const uint8_t *input = buffer;
    if (count > 1 && dev->ops->write_run_ex && count <= dev->ops->write_run_max) {
        const enum block_io_error_class result = block_call_write(dev, first, input, count);
        return block_retry_loop(dev, result, 1, first, count, NULL, input) == BLOCK_IO_OK ? 0 : -1;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (block_device_write(dev, first + i, input + (size_t)i * dev->block_size) != 0)
            return -1;
    }
    return 0;
}
