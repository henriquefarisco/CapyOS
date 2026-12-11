#ifndef SERVICES_CAPYPKG_FETCH_POOL_H
#define SERVICES_CAPYPKG_FETCH_POOL_H

#include "services/capypkg.h"

#define CAPYPKG_FETCH_WORKERS_DEFAULT 4u
#define CAPYPKG_FETCH_WORKERS_MIN 2u
#define CAPYPKG_FETCH_WORKERS_MAX 6u
#define CAPYPKG_DOWNLOAD_ATTEMPTS 4u

/* Delay after attempt 1, 2 or 3. The caller has already checked the limit. */
static inline uint64_t capypkg_retry_delay_us(unsigned attempts) {
    return 1000000u << (attempts - 1u);
}

struct tls_config;

enum capypkg_fetch_state {
    CAPYPKG_FETCH_CONNECTING,
    CAPYPKG_FETCH_DOWNLOADING,
    CAPYPKG_FETCH_RETRYING,
    CAPYPKG_FETCH_VERIFYING,
    CAPYPKG_FETCH_STAGED,
    CAPYPKG_FETCH_FAILED,
};

struct capypkg_fetch_observer {
    /* Payload bytes actually received in this pool run, including retries. */
    void (*sample)(void *context, uint64_t received, unsigned active, unsigned workers);
    void *context;
};

struct capypkg_prefetch {
    struct capypkg_entry entry;
    size_t bytes;
    int result;
    int attempted;
};

typedef void (*capypkg_prefetch_fn)(struct capypkg_prefetch *items, size_t count,
                                   const struct capypkg_fetch_observer *observer);

void capypkg_bootstrap_set_prefetcher(capypkg_prefetch_fn fetch);
int capypkg_prefetch_path(const struct capypkg_entry *entry,
                          char path[CAPYPKG_PATH_MAX]);
void capypkg_prefetch_progress(const char *name, enum capypkg_fetch_state state,
                               size_t bytes, size_t total);
int capypkg_install_prefetched(const struct capypkg_prefetch *job);

struct capypkg_fetch_job {
    const char *url;
    const char *sha256;
    size_t expected_bytes; /* zero if the catalog omits the length */
    void *context;
    size_t received;
    int result;
};

struct capypkg_fetch_ops {
    /* reset creates or truncates staging. write must persist the entire span.
     * finish closes staging and discards it on failure. The job's context
     * remains owned by the caller for the lifetime of the pool. */
    int (*reset)(void *context);
    int (*write)(void *context, const uint8_t *data, size_t len);
    int (*finish)(void *context, int keep);
    void (*status)(void *context, enum capypkg_fetch_state state, size_t received, size_t total);
};

/* The calling task owns all workers, transport and staging operations.
 * Progress callbacks run on that task, with no pool lock or task handoff. */
void capypkg_fetch_pool_run(struct capypkg_fetch_job *jobs, size_t count,
                            unsigned workers, const struct tls_config *tls,
                            const struct capypkg_fetch_ops *ops,
                            const struct capypkg_fetch_observer *observer);

#endif
