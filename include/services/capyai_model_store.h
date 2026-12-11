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

enum capyai_fg_stage_phase {
    CAPYAI_FG_PHASE_CHECK = 0,
    CAPYAI_FG_PHASE_DOWNLOAD,
    CAPYAI_FG_PHASE_VERIFY,
    CAPYAI_FG_PHASE_WRITE,
    CAPYAI_FG_PHASE_SEAL,
    CAPYAI_FG_PHASE_RETRY,
    CAPYAI_FG_PHASE_QUEUED,
    CAPYAI_FG_PHASE_CONNECT,
    CAPYAI_FG_PHASE_DONE,
    CAPYAI_FG_PHASE_FAILED,
};

typedef void (*capyai_fg_progress_fn)(size_t verified, size_t total, void *ctx);
typedef void (*capyai_fg_detail_progress_fn)(
    size_t part, size_t total_parts, enum capyai_fg_stage_phase phase,
    size_t cur_bytes, size_t total_bytes, void *ctx);

int capyai_fg_store_stage_progress(capyai_fg_fetch_fn fetch, void *ctx, void *buffer,
                                   size_t bytes, capyai_fg_progress_fn progress,
                                   void *progress_ctx);
int capyai_fg_store_stage_observed(capyai_fg_fetch_fn fetch, void *ctx, void *buffer,
                                   size_t bytes, capyai_fg_progress_fn progress,
                                   capyai_fg_detail_progress_fn detail,
                                   void *progress_ctx);

struct tls_config;
struct capypkg_fetch_observer;

struct capyai_fg_https_source {
    int (*url)(void *ctx, const char *path, char *url, size_t capacity);
    /* Return 0 for an embedded part, 1 for HTTPS, or -1 on local failure. */
    capyai_fg_fetch_fn embedded;
    const struct tls_config *tls;
    void *ctx;
    unsigned workers;
    const struct capypkg_fetch_observer *observer;
};

int capyai_fg_store_stage_https(const struct capyai_fg_https_source *source,
                                void *buffer, size_t buffer_bytes,
                                capyai_fg_progress_fn progress,
                                capyai_fg_detail_progress_fn detail, void *progress_ctx);
size_t capyai_fg_store_buffer_bytes(void);
/* Requires a system principal. Checks the durable marker, pack geometry and
 * installed worker metadata. The broker verifies the ELF bytes before launch. */
int capyai_fg_store_ready(void);
int capyai_fg_read_worker(void *buffer, size_t capacity, size_t *size);

/* Pure policy check over /system/install/profile.ini text: returns 1 only when
 * the user selected a FULL install (or CUSTOM explicitly including CapyAI),
 * and 0 for BASIC, missing, or malformed profiles. */
int capyai_fg_delivery_profile_allows(const char *profile_text,
                                      size_t profile_len);

#ifdef CAPYOS_FUNCTIONGEMMA_DELIVERY
/* Legacy poll entry point kept as an intentional no-op: AI model provisioning
 * now finishes synchronously before login/desktop so no background post-boot
 * AI download runs. */
void capyai_fg_delivery_poll(void);
/* Returns 1 when an installed profile requires FunctionGemma and the local
 * store is not yet ready/sealed. */
int capyai_fg_delivery_needs_prelogin_stage(void);
int capyai_fg_install_model(capyai_fg_progress_fn progress, void *ctx);
int capyai_fg_install_model_observed(capyai_fg_progress_fn progress,
                                     capyai_fg_detail_progress_fn detail,
                                     void *ctx, const struct capypkg_fetch_observer *observer);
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
