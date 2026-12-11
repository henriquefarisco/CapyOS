#include "services/capypkg_fetch_pool.h"

#include "arch/x86_64/timebase.h"
#include "net/https_stream.h"
#include "net/stack.h"
#include "security/sha256.h"

struct fetch_worker {
    struct https_stream *stream;
    struct capypkg_fetch_job *job;
    struct sha256_ctx hash;
    size_t total;
    uint64_t retry_at;
    unsigned attempts;
    int waiting;
};

static size_t expected_total(const struct fetch_worker *worker) {
    return worker->job->expected_bytes ? worker->job->expected_bytes : worker->total;
}

static void report(const struct fetch_worker *worker, const struct capypkg_fetch_ops *ops,
                   enum capypkg_fetch_state state) {
    if (ops->status) ops->status(worker->job->context, state,
                                 worker->job->received, expected_total(worker));
}

static void finish(struct fetch_worker *worker, const struct capypkg_fetch_ops *ops,
                   int result) {
    if (result != CAPYPKG_OK) https_stream_cancel(worker->stream);
    if (ops->finish(worker->job->context, result == CAPYPKG_OK) != 0 &&
        result == CAPYPKG_OK) result = CAPYPKG_ERR_STORAGE;
    report(worker, ops, result == CAPYPKG_OK ? CAPYPKG_FETCH_STAGED : CAPYPKG_FETCH_FAILED);
    worker->job->result = result;
    worker->job = NULL;
}

static int restart_staging(struct fetch_worker *worker, const struct capypkg_fetch_ops *ops) {
    worker->job->received = 0;
    worker->total = 0;
    sha256_init(&worker->hash);
    return ops->reset(worker->job->context);
}

static void retry(struct fetch_worker *worker, const struct capypkg_fetch_ops *ops,
                  int restart) {
    if (worker->attempts >= CAPYPKG_DOWNLOAD_ATTEMPTS) {
        finish(worker, ops, CAPYPKG_ERR_FETCH);
        return;
    }
    https_stream_cancel(worker->stream);
    size_t total = expected_total(worker);
    if (restart || (total && worker->job->received == total) ||
        worker->job->received == CAPYPKG_PAYLOAD_MAX) {
        if (restart_staging(worker, ops)) {
            finish(worker, ops, CAPYPKG_ERR_STORAGE);
            return;
        }
    }
    report(worker, ops, CAPYPKG_FETCH_RETRYING);
    worker->retry_at = x64_timebase_now_us() + capypkg_retry_delay_us(worker->attempts);
    worker->waiting = 1;
}

static int verify(struct fetch_worker *worker) {
    uint8_t digest[SHA256_DIGEST_SIZE];
    char text[CAPYPKG_SHA256_HEX_MAX];
    size_t total = expected_total(worker);
    if (!worker->job->received || (total && worker->job->received != total)) return -1;
    sha256_final(&worker->hash, digest);
    sha256_hex(digest, text);
    const char *expected = worker->job->sha256;
    for (size_t i = 0; i < CAPYPKG_SHA256_HEX_LEN; ++i) {
        char c = expected[i];
        if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
        if (c != text[i]) return -1;
    }
    return expected[CAPYPKG_SHA256_HEX_LEN] == '\0' ? 0 : -1;
}

static int step(struct fetch_worker *worker, const struct capypkg_fetch_ops *ops,
                uint64_t *received) {
    struct capypkg_fetch_job *job = worker->job;
    if (worker->waiting) {
        if (x64_timebase_now_us() < worker->retry_at) return 0;
        worker->waiting = 0;
        ++worker->attempts;
        if (https_stream_start(worker->stream, job->url, job->received) != 0) {
            finish(worker, ops, CAPYPKG_ERR_FETCH);
        } else {
            report(worker, ops, CAPYPKG_FETCH_CONNECTING);
        }
        return 1;
    }

    struct https_stream_event_data data;
    switch (https_stream_poll(worker->stream, &data)) {
    case HTTPS_STREAM_WAIT:
        return 0;
    case HTTPS_STREAM_PROGRESS:
        break;
    case HTTPS_STREAM_HEADERS:
        /* A server that ignores Range can send 200. Replace the partial
         * representation and reset the hash before consuming its body. */
        if (!data.offset && job->received && restart_staging(worker, ops) != 0) {
            finish(worker, ops, CAPYPKG_ERR_STORAGE);
        } else if (data.offset != job->received || data.total > CAPYPKG_PAYLOAD_MAX ||
                   (data.total && expected_total(worker) && data.total != expected_total(worker))) {
            finish(worker, ops, CAPYPKG_ERR_DIGEST);
        } else {
            worker->total = data.total;
            report(worker, ops, CAPYPKG_FETCH_DOWNLOADING);
        }
        break;
    case HTTPS_STREAM_DATA: {
        *received += data.length;
        size_t maximum = expected_total(worker);
        if (!maximum) maximum = CAPYPKG_PAYLOAD_MAX;
        if (data.length > maximum - job->received) {
            finish(worker, ops, CAPYPKG_ERR_DIGEST);
        } else if (ops->write(job->context, data.data, data.length) != 0) {
            finish(worker, ops, CAPYPKG_ERR_STORAGE);
        } else {
            sha256_update(&worker->hash, data.data, data.length);
            job->received += data.length;
            report(worker, ops, CAPYPKG_FETCH_DOWNLOADING);
        }
        break;
    }
    case HTTPS_STREAM_DONE:
        report(worker, ops, CAPYPKG_FETCH_VERIFYING);
        finish(worker, ops, verify(worker) ? CAPYPKG_ERR_DIGEST : CAPYPKG_OK);
        break;
    case HTTPS_STREAM_RETRY:
        retry(worker, ops, 0);
        break;
    case HTTPS_STREAM_RESTART:
        retry(worker, ops, 1);
        break;
    case HTTPS_STREAM_REJECTED:
        finish(worker, ops, CAPYPKG_ERR_FETCH);
        break;
    }
    return 1;
}

void capypkg_fetch_pool_run(struct capypkg_fetch_job *jobs, size_t count,
                            unsigned workers, const struct tls_config *tls,
                            const struct capypkg_fetch_ops *ops,
                            const struct capypkg_fetch_observer *observer) {
    struct fetch_worker slots[CAPYPKG_FETCH_WORKERS_MAX] = {{0}};
    if (!count) return;
    if (workers < CAPYPKG_FETCH_WORKERS_MIN || workers > CAPYPKG_FETCH_WORKERS_MAX)
        workers = CAPYPKG_FETCH_WORKERS_DEFAULT;
    const unsigned capacity = workers;
    if (count < workers) workers = (unsigned)count;
    unsigned available = 0;
    while (available < workers) {
        slots[available].stream = https_stream_create(tls);
        if (!slots[available].stream) break;
        ++available;
    }
    if (!available) {
        for (size_t i = 0; i < count; ++i) jobs[i].result = CAPYPKG_ERR_QUOTA;
        return;
    }

    size_t next = 0;
    uint64_t received = 0, last_report = x64_timebase_now_us();
    unsigned last_connections = 0;
    if (observer) observer->sample(observer->context, 0, 0, capacity);
    int active;
    do {
        active = 0;
        unsigned connections = 0;
        int progressed = net_stack_poll() > 0;
        for (unsigned i = 0; i < available; ++i) {
            struct fetch_worker *worker = &slots[i];
            if (!worker->job && next < count) {
                worker->job = &jobs[next++];
                worker->attempts = 0;
                worker->retry_at = 0;
                worker->waiting = 1;
                if (!worker->job->sha256 || worker->job->expected_bytes > CAPYPKG_PAYLOAD_MAX) {
                    finish(worker, ops, CAPYPKG_ERR_INVALID_ARG);
                } else if (restart_staging(worker, ops)) {
                    finish(worker, ops, CAPYPKG_ERR_STORAGE);
                }
                progressed = 1;
            }
            if (worker->job) {
                progressed |= step(worker, ops, &received);
                active |= worker->job != NULL;
                if (worker->job && !worker->waiting) ++connections;
            }
        }
        if (observer) {
            uint64_t now = x64_timebase_now_us();
            if (connections != last_connections || now - last_report >= 100000u) {
                observer->sample(observer->context, received, connections, capacity);
                last_connections = connections;
                last_report = now;
            }
        }
        if (!progressed && active) x64_timebase_wait_us(500u);
    } while (active || next < count);

    if (observer) observer->sample(observer->context, received, 0, capacity);
    for (unsigned i = 0; i < available; ++i) https_stream_destroy(slots[i].stream);
}
