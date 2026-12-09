#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fs/block.h"
#include "memory/kmem.h"

struct mem_backend {
    uint32_t block_size;
    uint32_t block_count;
    uint8_t *data;
    uint32_t flush_count;
    uint32_t run_read_calls;
    uint32_t run_write_calls;
    enum block_io_error_class flush_result;
};

static int mem_read(void *ctx, uint32_t block_no, void *buffer) {
    struct mem_backend *m = (struct mem_backend *)ctx;
    if (block_no >= m->block_count) {
        return -1;
    }
    memcpy(buffer, m->data + block_no * m->block_size, m->block_size);
    return 0;
}

static int mem_write(void *ctx, uint32_t block_no, const void *buffer) {
    struct mem_backend *m = (struct mem_backend *)ctx;
    if (block_no >= m->block_count) {
        return -1;
    }
    memcpy(m->data + block_no * m->block_size, buffer, m->block_size);
    return 0;
}

static enum block_io_error_class mem_flush_ex(void *ctx) {
    struct mem_backend *m = (struct mem_backend *)ctx;
    m->flush_count++;
    return m->flush_result;
}

static enum block_io_error_class mem_read_run_ex(void *ctx, uint32_t first,
                                                 uint32_t count, void *buffer) {
    struct mem_backend *m = (struct mem_backend *)ctx;
    if (first >= m->block_count || count > m->block_count - first)
        return BLOCK_IO_ERR_PERMANENT;
    m->run_read_calls++;
    memcpy(buffer, m->data + (size_t)first * m->block_size,
           (size_t)count * m->block_size);
    return BLOCK_IO_OK;
}

static enum block_io_error_class mem_write_run_ex(void *ctx, uint32_t first,
                                                  uint32_t count,
                                                  const void *buffer) {
    struct mem_backend *m = (struct mem_backend *)ctx;
    if (first >= m->block_count || count > m->block_count - first)
        return BLOCK_IO_ERR_PERMANENT;
    m->run_write_calls++;
    memcpy(m->data + (size_t)first * m->block_size, buffer,
           (size_t)count * m->block_size);
    return BLOCK_IO_OK;
}

static struct block_device_ops g_mem_ops = {
    .read_block = mem_read,
    .write_block = mem_write,
};

static struct block_device_ops g_mem_flush_ops = {
    .read_block = mem_read,
    .write_block = mem_write,
    .flush_ex = mem_flush_ex,
    .read_run_ex = mem_read_run_ex,
    .read_run_max = 128u,
    .write_run_ex = mem_write_run_ex,
    .write_run_max = 128u,
};

static void mem_backend_init(struct mem_backend *m, uint32_t block_size, uint32_t block_count) {
    m->block_size = block_size;
    m->block_count = block_count;
    m->data = (uint8_t *)calloc(block_count, block_size);
    m->flush_count = 0u;
    m->run_read_calls = 0u;
    m->run_write_calls = 0u;
    m->flush_result = BLOCK_IO_OK;
}

static void mem_backend_free(struct mem_backend *m) {
    free(m->data);
    m->data = NULL;
}

static int test_offset_wrap_basic(void) {
    struct mem_backend mem;
    mem_backend_init(&mem, 512, 8);
    struct block_device base = { .name = "mem", .block_size = 512, .block_count = 8, .ctx = &mem, .ops = &g_mem_ops };

    struct block_device *view = block_offset_wrap(&base, 2, 4);
    if (!view) {
        printf("[offset] falha ao criar wrapper\n");
        mem_backend_free(&mem);
        return 1;
    }

    uint8_t pattern[512];
    memset(pattern, 0xA5, sizeof(pattern));
    if (block_device_write(view, 0, pattern) != 0) {
        printf("[offset] write falhou\n");
        return 1;
    }

    uint8_t check[512];
    memset(check, 0, sizeof(check));
    if (block_device_read(view, 0, check) != 0 || memcmp(check, pattern, sizeof(check)) != 0) {
        printf("[offset] leitura divergente\n");
        return 1;
    }

    uint8_t raw[512];
    mem_read(&mem, 2, raw);
    if (memcmp(raw, pattern, sizeof(raw)) != 0) {
        printf("[offset] backend nao recebeu dados esperados\n");
        return 1;
    }

    kfree(view->ctx);
    kfree(view);
    mem_backend_free(&mem);
    return 0;
}

static int test_chunk_wrap_rw(void) {
    struct mem_backend mem;
    mem_backend_init(&mem, 512, 16);
    struct block_device base = { .name = "mem", .block_size = 512, .block_count = 16, .ctx = &mem, .ops = &g_mem_ops };

    struct block_device *chunked = block_chunked_wrap(&base, 1024);
    if (!chunked) {
        printf("[chunk] falha ao criar wrapper 1KiB\n");
        mem_backend_free(&mem);
        return 1;
    }

    uint8_t pattern[1024];
    for (size_t i = 0; i < sizeof(pattern); ++i) {
        pattern[i] = (uint8_t)(i & 0xFF);
    }
    if (block_device_write(chunked, 1, pattern) != 0) {
        printf("[chunk] write falhou\n");
        return 1;
    }

    uint8_t raw0[512], raw1[512];
    mem_read(&mem, 2, raw0);
    mem_read(&mem, 3, raw1);
    if (memcmp(raw0, pattern, 512) != 0 || memcmp(raw1, pattern + 512, 512) != 0) {
        printf("[chunk] write nao espalhou pelos blocos base\n");
        return 1;
    }

    uint8_t readback[1024];
    memset(readback, 0, sizeof(readback));
    if (block_device_read(chunked, 1, readback) != 0 || memcmp(readback, pattern, sizeof(readback)) != 0) {
        printf("[chunk] leitura reagrupada falhou\n");
        return 1;
    }

    kfree(chunked->ctx);
    kfree(chunked);
    mem_backend_free(&mem);
    return 0;
}

static int test_chunk_offset_combo(void) {
    struct mem_backend mem;
    mem_backend_init(&mem, 512, 4096);
    struct block_device base = { .name = "disk", .block_size = 512, .block_count = 4096, .ctx = &mem, .ops = &g_mem_ops };

    struct block_device *offset = block_offset_wrap(&base, 2048, 1024);
    struct block_device *chunked = block_chunked_wrap(offset, 4096);
    if (!offset || !chunked) {
        printf("[combo] wrappers nao criados\n");
        return 1;
    }

    uint8_t payload[4096];
    memset(payload, 0x3C, sizeof(payload));
    if (block_device_write(chunked, 1, payload) != 0) {
        printf("[combo] write falhou\n");
        return 1;
    }

    uint8_t raw_head[512];
    mem_read(&mem, 2048 + 8, raw_head);
    if (raw_head[0] != 0x3C) {
        printf("[combo] dados nao chegaram no offset esperado\n");
        return 1;
    }

    uint8_t readback[4096];
    memset(readback, 0, sizeof(readback));
    if (block_device_read(chunked, 1, readback) != 0 || memcmp(readback, payload, sizeof(readback)) != 0) {
        printf("[combo] leitura apos offset+chunk divergiu\n");
        return 1;
    }

    kfree(chunked->ctx);
    kfree(chunked);
    kfree(offset->ctx);
    kfree(offset);
    mem_backend_free(&mem);
    return 0;
}

static int test_wrappers_forward_flush_capability(void) {
    struct mem_backend mem;
    struct block_device base;
    struct block_device *offset;
    struct block_device *chunked;
    mem_backend_init(&mem, 512, 16);
    base = (struct block_device){.name = "mem", .block_size = 512,
                                 .block_count = 16, .ctx = &mem,
                                 .ops = &g_mem_flush_ops};
    offset = block_offset_wrap(&base, 2, 8);
    chunked = block_chunked_wrap(offset, 1024);
    if (!offset || !chunked || !block_device_supports_flush(offset) ||
        !block_device_supports_flush(chunked) || block_device_flush(chunked) != 0 ||
        mem.flush_count != 1u) {
        printf("[wrappers] flush capability/forwarding failed\n");
        return 1;
    }
    mem.flush_count = 0u;
    mem.flush_result = BLOCK_IO_ERR_TRANSIENT;
    if (block_device_flush_ex(chunked) != BLOCK_IO_ERR_TRANSIENT ||
        mem.flush_count != 4u) {
        printf("[wrappers] transient flush retry budget multiplied\n");
        return 1;
    }
    mem.flush_count = 0u;
    mem.flush_result = BLOCK_IO_ERR_TIMEOUT;
    if (block_device_flush_ex(chunked) != BLOCK_IO_ERR_TIMEOUT ||
        mem.flush_count != 1u) {
        printf("[wrappers] timeout flush retried\n");
        return 1;
    }
    kfree(chunked->ctx);
    kfree(chunked);
    kfree(offset->ctx);
    kfree(offset);
    mem_backend_free(&mem);
    return 0;
}

static int test_wrappers_hide_missing_flush(void) {
    struct mem_backend mem;
    struct block_device base;
    struct block_device *offset;
    struct block_device *chunked;
    mem_backend_init(&mem, 512, 16);
    base = (struct block_device){.name = "mem", .block_size = 512,
                                 .block_count = 16, .ctx = &mem,
                                 .ops = &g_mem_ops};
    offset = block_offset_wrap(&base, 2, 8);
    chunked = block_chunked_wrap(offset, 1024);
    if (!offset || !chunked || block_device_supports_flush(offset) ||
        block_device_supports_flush(chunked) || block_device_flush(chunked) == 0 ||
        mem.flush_count != 0u) {
        printf("[wrappers] missing flush capability leaked\n");
        return 1;
    }
    kfree(chunked->ctx);
    kfree(chunked);
    kfree(offset->ctx);
    kfree(offset);
    mem_backend_free(&mem);
    return 0;
}

static int test_offset_invalid_range(void) {
    struct mem_backend mem;
    mem_backend_init(&mem, 512, 16);
    struct block_device base = { .name = "mem", .block_size = 512, .block_count = 16, .ctx = &mem, .ops = &g_mem_ops };
    struct block_device *bad = block_offset_wrap(&base, 20, 4);
    mem_backend_free(&mem);
    if (bad) {
        printf("[offset] aceitou faixa fora do disco\n");
        kfree(bad->ctx);
        kfree(bad);
        return 1;
    }
    return 0;
}

static int test_vectorized_run_forwarding(void) {
    struct mem_backend mem;
    mem_backend_init(&mem, 512, 512);
    struct block_device base = {
        .name = "mem-run", .block_size = 512, .block_count = 512,
        .ctx = &mem, .ops = &g_mem_flush_ops
    };
    struct block_device *offset = block_offset_wrap(&base, 64, 256);
    struct block_device *chunked = block_chunked_wrap(offset, 4096);
    if (!offset || !chunked || chunked->ops->write_run_max != 16u ||
        chunked->ops->read_run_max != 16u) {
        printf("[wrappers] vectorized run_max propagation failed\n");
        return 1;
    }
    uint8_t *wbuf = (uint8_t *)malloc(65536);
    uint8_t *rbuf = (uint8_t *)calloc(1, 65536);
    for (size_t i = 0; i < 65536; ++i) wbuf[i] = (uint8_t)((i * 7u + 3u) & 0xFFu);
    if (block_device_write_run(chunked, 2u, 16u, wbuf) != 0 ||
        mem.run_write_calls != 1u ||
        block_device_read_run(chunked, 2u, 16u, rbuf) != 0 ||
        mem.run_read_calls != 1u ||
        memcmp(wbuf, rbuf, 65536) != 0) {
        printf("[wrappers] 64KiB write_run/read_run coalescing failed\n");
        free(wbuf);
        free(rbuf);
        return 1;
    }
    free(wbuf);
    free(rbuf);
    kfree(chunked->ctx);
    kfree(chunked);
    kfree(offset->ctx);
    kfree(offset);
    mem_backend_free(&mem);
    return 0;
}

int run_block_wrapper_tests(void) {
    int fails = 0;
    fails += test_offset_wrap_basic();
    fails += test_chunk_wrap_rw();
    fails += test_chunk_offset_combo();
    fails += test_wrappers_forward_flush_capability();
    fails += test_wrappers_hide_missing_flush();
    fails += test_offset_invalid_range();
    fails += test_vectorized_run_forwarding();
    if (fails == 0) {
        printf("[tests] block_wrappers OK\n");
    }
    return fails;
}
