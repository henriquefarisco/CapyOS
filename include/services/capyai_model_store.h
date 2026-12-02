#ifndef CAPYAI_MODEL_STORE_H
#define CAPYAI_MODEL_STORE_H

#include <stddef.h>
#include <stdint.h>

enum capyai_fg_component {
    CAPYAI_FG_WEIGHTS,
    CAPYAI_FG_TOKENIZER,
    CAPYAI_FG_SELECTOR,
};

/* The fetcher receives only fixed paths from the kernel's authenticated
 * catalog. It must return the exact response length, and fail on overflow. */
typedef int (*capyai_fg_fetch_fn)(void *ctx, const char *path, void *out,
                                 size_t capacity, size_t *size);

enum capyai_fg_stage_result {
    CAPYAI_FG_STAGE_OK = 0,
    CAPYAI_FG_STAGE_INVALID = -1,
    CAPYAI_FG_STAGE_BUSY = -2,
    CAPYAI_FG_STAGE_STORAGE = -3,
    CAPYAI_FG_STAGE_FETCH = -4,
    CAPYAI_FG_STAGE_INTEGRITY = -5,
    CAPYAI_FG_STAGE_CAPACITY = -6,
};

size_t capyai_fg_store_buffer_bytes(void);
/* Requires a system principal. Checks the durable marker and pack geometry. */
int capyai_fg_store_ready(void);

#ifdef CAPYOS_FUNCTIONGEMMA_DELIVERY
/* Queue delivery from the trusted build's origin when persistent setup and
 * network configuration are ready. The poll itself performs no transfer. */
void capyai_fg_delivery_poll(void);
#endif

/* Use only from a trusted system task on a mounted persistent root. A failed
 * operation retains authenticated parts for retry and does not activate a
 * partial model. The caller owns a buffer of store_buffer_bytes() bytes. */
int capyai_fg_store_stage(capyai_fg_fetch_fn fetch, void *ctx, void *buffer,
                          size_t buffer_bytes);

struct capyai_fg_store_reader {
    uint8_t *buffer;
    size_t cached_part;
};

/* Reader and buffer are exclusive to the calling worker. Every part loaded
 * into the buffer is authenticated before any of its bytes are returned. */
int capyai_fg_store_open(struct capyai_fg_store_reader *reader, void *buffer,
                         size_t buffer_bytes);
int capyai_fg_store_read(struct capyai_fg_store_reader *reader,
                         enum capyai_fg_component component, uint32_t offset,
                         void *out, size_t bytes);

#endif
