/* Host tests for the unified block_device retry loop (Slice 3E.2.B).
 *
 * The driver is mocked with a programmable sequence of classes so
 * we can audit the budget and the reset escalation deterministically.
 */

#include "drivers/storage/block_error.h"
#include "fs/block.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int g_failures = 0;

static void fail(const char *msg) {
    printf("[block-retry] FAIL: %s\n", msg);
    g_failures++;
}

#define MOCK_SEQ_MAX 16

struct mock_ctx {
    enum block_io_error_class seq[MOCK_SEQ_MAX];
    int seq_len;
    int seq_idx;
    int read_calls;
    int read_run_calls;
    uint32_t read_run_first;
    uint32_t read_run_count;
    int write_calls;
    int flush_calls;
    int reset_calls;
    int reset_result; /* 0 success, -1 failure */
};

static enum block_io_error_class mock_read_ex(void *opaque, uint32_t blk,
                                              void *buf) {
    struct mock_ctx *m = (struct mock_ctx *)opaque;
    enum block_io_error_class cls;
    (void)blk;
    (void)buf;
    if (m->seq_idx >= m->seq_len) {
        return BLOCK_IO_OK;
    }
    cls = m->seq[m->seq_idx++];
    m->read_calls++;
    return cls;
}

static enum block_io_error_class mock_read_run_ex(void *opaque, uint32_t first,
                                                 uint32_t count, void *buffer) {
    struct mock_ctx *m = opaque;
    (void)buffer;
    m->read_run_calls++;
    m->read_run_first = first;
    m->read_run_count = count;
    return m->seq_idx < m->seq_len ? m->seq[m->seq_idx++] : BLOCK_IO_OK;
}

static enum block_io_error_class mock_write_ex(void *opaque, uint32_t blk,
                                               const void *buf) {
    struct mock_ctx *m = (struct mock_ctx *)opaque;
    enum block_io_error_class cls;
    (void)blk;
    (void)buf;
    if (m->seq_idx >= m->seq_len) {
        return BLOCK_IO_OK;
    }
    cls = m->seq[m->seq_idx++];
    m->write_calls++;
    return cls;
}

static enum block_io_error_class mock_flush_ex(void *opaque) {
    struct mock_ctx *m = (struct mock_ctx *)opaque;
    enum block_io_error_class cls;
    m->flush_calls++;
    if (m->seq_idx >= m->seq_len) {
        return BLOCK_IO_OK;
    }
    cls = m->seq[m->seq_idx++];
    return cls;
}

static int mock_reset(void *opaque) {
    struct mock_ctx *m = (struct mock_ctx *)opaque;
    m->reset_calls++;
    return m->reset_result;
}

static void setup_dev(struct block_device *dev, struct block_device_ops *ops,
                      struct mock_ctx *m) {
    memset(m, 0, sizeof(*m));
    m->reset_result = 0;
    memset(ops, 0, sizeof(*ops));
    ops->read_block_ex = mock_read_ex;
    ops->write_block_ex = mock_write_ex;
    ops->reset = mock_reset;
    ops->flush_ex = mock_flush_ex;
    memset(dev, 0, sizeof(*dev));
    dev->block_size = 512;
    dev->block_count = 1024;
    dev->ctx = m;
    dev->ops = ops;
}

/* ---- Tests ---- */

static void test_immediate_success(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    enum block_io_error_class cls;
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_OK;
    m.seq_len = 1;
    cls = block_device_read_ex(&dev, 0, buf);
    if (cls != BLOCK_IO_OK) fail("immediate OK must return OK");
    if (m.read_calls != 1) fail("immediate OK must dispatch exactly once");
    if (m.reset_calls != 0) fail("immediate OK must not invoke reset");
}

static void test_transient_recovers_within_budget(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    enum block_io_error_class cls;
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_ERR_TRANSIENT;
    m.seq[1] = BLOCK_IO_ERR_TRANSIENT;
    m.seq[2] = BLOCK_IO_OK;
    m.seq_len = 3;
    cls = block_device_read_ex(&dev, 0, buf);
    if (cls != BLOCK_IO_OK) fail("transient->OK within budget must return OK");
    if (m.read_calls != 3) fail("must dispatch 3 times for 2 retries");
    if (m.reset_calls != 0) fail("transient must not trigger reset");
}

static void test_transient_exhausts_budget(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    enum block_io_error_class cls;
    setup_dev(&dev, &ops, &m);
    /* 4 TRANSIENT in a row = initial + 3 retries = budget exhausted. */
    for (int i = 0; i < 4; i++) m.seq[i] = BLOCK_IO_ERR_TRANSIENT;
    m.seq_len = 4;
    cls = block_device_read_ex(&dev, 0, buf);
    if (cls != BLOCK_IO_ERR_TRANSIENT) {
        fail("exhausted transient budget must surface TRANSIENT");
    }
    if (m.read_calls != 4) fail("must dispatch exactly 4 times (1 + 3 retries)");
}

static void test_permanent_no_retry(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    enum block_io_error_class cls;
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_ERR_PERMANENT;
    m.seq[1] = BLOCK_IO_OK; /* would mask the bug if loop continued */
    m.seq_len = 2;
    cls = block_device_read_ex(&dev, 0, buf);
    if (cls != BLOCK_IO_ERR_PERMANENT) fail("PERMANENT must surface immediately");
    if (m.read_calls != 1) fail("PERMANENT must not retry");
}

static void test_device_gone_no_retry(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    enum block_io_error_class cls;
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_ERR_DEVICE_GONE;
    m.seq_len = 1;
    cls = block_device_read_ex(&dev, 0, buf);
    if (cls != BLOCK_IO_ERR_DEVICE_GONE) {
        fail("DEVICE_GONE must surface immediately");
    }
    if (m.read_calls != 1) fail("DEVICE_GONE must not retry");
    if (m.reset_calls != 0) fail("DEVICE_GONE must not invoke reset");
}

static void test_timeout_resets_and_retries(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    enum block_io_error_class cls;
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_ERR_TIMEOUT;
    m.seq[1] = BLOCK_IO_OK; /* second attempt after reset succeeds */
    m.seq_len = 2;
    cls = block_device_read_ex(&dev, 0, buf);
    if (cls != BLOCK_IO_OK) fail("TIMEOUT must recover via reset + retry");
    if (m.reset_calls != 1) fail("TIMEOUT must invoke reset exactly once");
    if (m.read_calls != 2) {
        fail("TIMEOUT must dispatch exactly twice (initial + 1 retry)");
    }
}

static void test_timeout_no_reset_op_is_permanent(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    enum block_io_error_class cls;
    setup_dev(&dev, &ops, &m);
    ops.reset = NULL; /* driver has no reset path */
    m.seq[0] = BLOCK_IO_ERR_TIMEOUT;
    m.seq_len = 1;
    cls = block_device_read_ex(&dev, 0, buf);
    if (cls != BLOCK_IO_ERR_PERMANENT) {
        fail("TIMEOUT with no reset op must surface as PERMANENT");
    }
    if (m.read_calls != 1) fail("must not retry without reset");
}

static void test_timeout_reset_fails_is_permanent(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    enum block_io_error_class cls;
    setup_dev(&dev, &ops, &m);
    m.reset_result = -1;
    m.seq[0] = BLOCK_IO_ERR_TIMEOUT;
    m.seq_len = 1;
    cls = block_device_read_ex(&dev, 0, buf);
    if (cls != BLOCK_IO_ERR_PERMANENT) {
        fail("TIMEOUT with failing reset must surface as PERMANENT");
    }
    if (m.reset_calls != 1) fail("must attempt reset exactly once");
    if (m.read_calls != 1) fail("must not retry if reset failed");
}

static void test_timeout_followed_by_timeout_surfaces(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    enum block_io_error_class cls;
    setup_dev(&dev, &ops, &m);
    /* Timeout, reset succeeds, retry also times out. Budget = 1,
     * so the second TIMEOUT must surface (we do not loop forever
     * resetting). */
    m.seq[0] = BLOCK_IO_ERR_TIMEOUT;
    m.seq[1] = BLOCK_IO_ERR_TIMEOUT;
    m.seq_len = 2;
    cls = block_device_read_ex(&dev, 0, buf);
    if (cls != BLOCK_IO_ERR_TIMEOUT) {
        fail("second TIMEOUT after reset must surface as TIMEOUT");
    }
    if (m.reset_calls != 1) fail("reset must be attempted only once");
    if (m.read_calls != 2) fail("must dispatch exactly 1 initial + 1 retry");
}

static void test_write_path_applies_same_policy(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    enum block_io_error_class cls;
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_ERR_TRANSIENT;
    m.seq[1] = BLOCK_IO_OK;
    m.seq_len = 2;
    cls = block_device_write_ex(&dev, 0, buf);
    if (cls != BLOCK_IO_OK) fail("write retry must recover from TRANSIENT");
    if (m.write_calls != 2) fail("write must dispatch twice (1 + 1 retry)");
    if (m.read_calls != 0) fail("write path must not invoke read_block_ex");
}

static void test_invalid_input_is_permanent(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    uint8_t buf[16];
    setup_dev(&dev, &ops, &m);
    if (block_device_read_ex(NULL, 0, buf) != BLOCK_IO_ERR_PERMANENT) {
        fail("NULL dev must be PERMANENT");
    }
    if (block_device_read_ex(&dev, 0, NULL) != BLOCK_IO_ERR_PERMANENT) {
        fail("NULL buffer must be PERMANENT");
    }
    if (block_device_read_ex(&dev, dev.block_count, buf) !=
        BLOCK_IO_ERR_PERMANENT) {
        fail("out-of-range block must be PERMANENT");
    }
    if (m.read_calls != 0) fail("invalid input must not dispatch read");
}

/* Legacy ABI fast-path: a driver that only exposes read_block must
 * NOT pay the retry loop overhead (zero reset calls). */
static int legacy_read(void *ctx, uint32_t blk, void *buf) {
    (void)blk;
    (void)buf;
    int *calls = (int *)ctx;
    (*calls)++;
    return 0;
}

static void test_legacy_driver_no_retry_overhead(void) {
    struct block_device dev;
    struct block_device_ops ops;
    int calls = 0;
    uint8_t buf[16];
    int rc;
    memset(&ops, 0, sizeof(ops));
    ops.read_block = legacy_read;
    memset(&dev, 0, sizeof(dev));
    dev.block_size = 512;
    dev.block_count = 10;
    dev.ctx = &calls;
    dev.ops = &ops;
    rc = block_device_read(&dev, 0, buf);
    if (rc != 0) fail("legacy driver must succeed");
    if (calls != 1) fail("legacy driver must dispatch exactly once");
}

static void test_flush_success_and_transient_budget(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_OK;
    m.seq_len = 1;
    if (!block_device_supports_flush(&dev)) fail("flush capability must be visible");
    if (block_device_flush_ex(&dev) != BLOCK_IO_OK || m.flush_calls != 1)
        fail("flush OK must dispatch once");
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_ERR_TRANSIENT;
    m.seq[1] = BLOCK_IO_ERR_TRANSIENT;
    m.seq[2] = BLOCK_IO_OK;
    m.seq_len = 3;
    if (block_device_flush_ex(&dev) != BLOCK_IO_OK || m.flush_calls != 3)
        fail("flush TRANSIENT must recover within budget");
    if (m.reset_calls != 0) fail("flush TRANSIENT must not reset");
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_ERR_TRANSIENT;
    m.seq[1] = BLOCK_IO_ERR_TIMEOUT;
    m.seq[2] = BLOCK_IO_OK;
    m.seq_len = 3;
    if (block_device_flush_ex(&dev) != BLOCK_IO_ERR_TIMEOUT ||
        m.flush_calls != 2 || m.reset_calls != 0)
        fail("flush TRANSIENT then TIMEOUT must stop immediately");
    setup_dev(&dev, &ops, &m);
    for (int i = 0; i < 4; ++i) m.seq[i] = BLOCK_IO_ERR_TRANSIENT;
    m.seq_len = 4;
    if (block_device_flush_ex(&dev) != BLOCK_IO_ERR_TRANSIENT ||
        m.flush_calls != 4)
        fail("flush TRANSIENT budget must stop after 3 retries");
}

static void test_flush_timeout_and_terminal_errors_do_not_retry(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx m;
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_ERR_TIMEOUT;
    m.seq[1] = BLOCK_IO_OK;
    m.seq_len = 2;
    if (block_device_flush_ex(&dev) != BLOCK_IO_ERR_TIMEOUT ||
        m.flush_calls != 1 || m.reset_calls != 0)
        fail("flush TIMEOUT must return immediately without reset or retry");
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_ERR_PERMANENT;
    m.seq_len = 1;
    if (block_device_flush_ex(&dev) != BLOCK_IO_ERR_PERMANENT ||
        m.flush_calls != 1)
        fail("flush PERMANENT must not retry");
    setup_dev(&dev, &ops, &m);
    m.seq[0] = BLOCK_IO_ERR_DEVICE_GONE;
    m.seq_len = 1;
    if (block_device_flush_ex(&dev) != BLOCK_IO_ERR_DEVICE_GONE ||
        m.flush_calls != 1)
        fail("flush DEVICE_GONE must not retry");
}

static int legacy_flush(void *ctx) {
    int *calls = (int *)ctx;
    (*calls)++;
    return 0;
}

static int legacy_flush_fail(void *ctx) {
    int *calls = (int *)ctx;
    (*calls)++;
    return -1;
}

static void test_flush_absent_and_legacy_collapse(void) {
    struct block_device dev;
    struct block_device_ops ops;
    int calls = 0;
    memset(&ops, 0, sizeof(ops));
    memset(&dev, 0, sizeof(dev));
    dev.ctx = &calls;
    dev.ops = &ops;
    if (block_device_supports_flush(&dev) || block_device_flush(&dev) == 0 ||
        block_device_flush_ex(&dev) != BLOCK_IO_ERR_PERMANENT)
        fail("missing flush capability must fail closed");
    ops.flush = legacy_flush;
    if (!block_device_supports_flush(&dev) || block_device_flush(&dev) != 0 ||
        calls != 1)
        fail("legacy flush must collapse success to zero");
    calls = 0;
    ops.flush = legacy_flush_fail;
    if (block_device_flush_ex(&dev) != BLOCK_IO_ERR_PERMANENT || calls != 1)
        fail("legacy flush failure must classify permanent without retry");
    if (block_device_flush(&dev) != -1 || calls != 2)
        fail("legacy flush failure must collapse to minus one");
}

static void test_read_run_bounds_and_retry(void) {
    struct block_device dev;
    struct block_device_ops ops;
    struct mock_ctx mock;
    uint8_t buffer[8 * 512];
    setup_dev(&dev, &ops, &mock);
    ops.read_run_ex = mock_read_run_ex;
    ops.read_run_max = 8;
    mock.seq[0] = BLOCK_IO_ERR_TIMEOUT;
    mock.seq[1] = BLOCK_IO_OK;
    mock.seq_len = 2;
    if (block_device_read_run(&dev, 5, 8, buffer) != 0 || mock.reset_calls != 1 ||
        mock.read_run_calls != 2 || mock.read_run_first != 5 || mock.read_run_count != 8)
        fail("contiguous reads must keep the requested range across timeout recovery");
    if (block_device_read_run(&dev, dev.block_count - 7, 8, buffer) == 0 ||
        block_device_read_run(&dev, 0, 0, buffer) == 0 || mock.read_run_calls != 2)
        fail("invalid contiguous reads must fail before dispatch");
    ops.read_run_max = 4;
    mock.seq_idx = 0;
    mock.seq_len = 8;
    memset(mock.seq, 0, sizeof(mock.seq));
    if (block_device_read_run(&dev, 5, 8, buffer) != 0 || mock.read_calls != 8 ||
        mock.read_run_calls != 2)
        fail("unsupported read sizes must use the existing per-sector path");
}

int run_block_retry_tests(void) {
    g_failures = 0;
    test_immediate_success();
    test_transient_recovers_within_budget();
    test_transient_exhausts_budget();
    test_permanent_no_retry();
    test_device_gone_no_retry();
    test_timeout_resets_and_retries();
    test_timeout_no_reset_op_is_permanent();
    test_timeout_reset_fails_is_permanent();
    test_timeout_followed_by_timeout_surfaces();
    test_write_path_applies_same_policy();
    test_invalid_input_is_permanent();
    test_legacy_driver_no_retry_overhead();
    test_flush_success_and_transient_budget();
    test_flush_timeout_and_terminal_errors_do_not_retry();
    test_flush_absent_and_legacy_collapse();
    test_read_run_bounds_and_retry();
    if (g_failures == 0) printf("[tests] block_retry OK\n");
    return g_failures;
}
