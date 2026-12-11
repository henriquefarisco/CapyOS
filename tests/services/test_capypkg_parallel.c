#include "services/capypkg_fetch_pool.h"
#include "net/dns_cache.h"
#include "net/http.h"
#include "net/socket.h"
#include "net/stack.h"
#include "security/sha256.h"
#include "security/tls_poll.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JOB_COUNT 8
#define PARTIAL 7u
#define RESPONSE_DELAY_US 250000u

static const char payload[] = "the package contents for concurrent streaming";
static uint64_t now;
static uint64_t response_delay_us;
static unsigned active, peak, connections;
static unsigned requests[JOB_COUNT], resumed[JOB_COUNT];
static int retry_fixture, exhaust_retries;
static int sockets[SOCKET_MAX];
int g_http_last_error;
int g_http_last_status_code;

struct tls_context {
    int fd, inflight, disconnect;
    uint64_t response_ready_at;
    char response[512];
    size_t used, offset;
};

struct staging {
    uint8_t data[sizeof(payload)];
    size_t bytes;
    unsigned resets, retries;
    uint64_t retry_at;
    int kept;
};

void *kalloc(size_t size) { return malloc(size); }
void kfree(void *p) { free(p); }
uint64_t x64_timebase_now_us(void) { return now; }
void x64_timebase_wait_us(uint64_t delay) { now += delay; }
int net_stack_poll(void) { now += 100; return 0; }
int dns_cache_lookup(const char *name, uint32_t *ip) { (void)name; (void)ip; return -1; }
void dns_cache_insert(const char *name, uint32_t ip, uint32_t ttl) {
    (void)name; (void)ip; (void)ttl;
}
int net_stack_dns_resolve(const char *host, uint32_t timeout, uint32_t *ip,
                          uint32_t *ttl, uint32_t *negative) {
    (void)host; (void)timeout; (void)ip; (void)ttl; (void)negative;
    assert(!"fixture uses IPv4 literals");
    return -1;
}

int socket_create(int domain, int type, int proto) {
    assert(domain == AF_INET && type == SOCK_STREAM && proto == IPPROTO_TCP);
    for (int fd = 0; fd < SOCKET_MAX; ++fd) {
        if (!sockets[fd]) {
            ++connections;
            sockets[fd] = 1;
            return fd;
        }
    }
    return -1;
}
int socket_connect_start(int fd, const struct sockaddr_in *address) {
    assert(sockets[fd] && address->sin_family == AF_INET);
    return 0;
}
int socket_connect_poll(int fd) { return sockets[fd]; }
void socket_connect_retransmit(int fd) { (void)fd; }
int socket_tcp_is_idle_established(int fd) { return sockets[fd]; }
int socket_close(int fd) { assert(sockets[fd]); sockets[fd] = 0; return 0; }

struct tls_context *tls_connect_start(int fd, const char *host, const struct tls_config *config) {
    assert(sockets[fd] && config->verify_peer && strcmp(host, "127.0.0.1") == 0);
    struct tls_context *ctx = calloc(1, sizeof(*ctx));
    assert(ctx);
    ctx->fd = fd;
    return ctx;
}
static void end_response(struct tls_context *ctx) {
    if (ctx->inflight) {
        --active;
        ctx->inflight = 0;
    }
}
void tls_free(struct tls_context *ctx) { end_response(ctx); free(ctx); }
int tls_connect_poll(struct tls_context *ctx) { return sockets[ctx->fd]; }

int tls_send_poll(struct tls_context *ctx, const void *data, size_t len) {
    char request[4096];
    assert(len < sizeof(request));
    memcpy(request, data, len);
    request[len] = 0;
    assert(strncmp(request, "GET /", 5) == 0 && !ctx->inflight);
    int job = request[5] - '0';
    assert(job >= 0 && job < JOB_COUNT);
    int attempt = ++requests[job];
    const char *range = strstr(request, "\r\nRange: bytes=");
    if (range) {
        assert(!strncmp(range, "\r\nRange: bytes=7-\r\n", 19));
        ++resumed[job];
    }

    size_t total = sizeof(payload) - 1u;
    size_t first = range && job != 1 ? PARTIAL : 0u;
    size_t bytes = total - first;
    ctx->disconnect = !response_delay_us && job <= 2 && attempt == 1;
    if (ctx->disconnect) bytes = PARTIAL;
    int head;
    if (retry_fixture && attempt >= 2 && (attempt < 4 || exhaust_retries)) {
        assert((attempt == 2) == (range != NULL));
        const char *status = attempt == 2 ? "416 Range Not Satisfiable" :
                              attempt == 3 ? "404 Not Found" : "503 Unavailable";
        head = snprintf(ctx->response, sizeof(ctx->response),
                        "HTTP/1.1 %s\r\nContent-Length: 0\r\n\r\n", status);
        bytes = 0;
    } else if (first) {
        size_t reported = job == 2 ? first + 1u : first;
        head = snprintf(ctx->response, sizeof(ctx->response),
                        "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes %zu-%zu/%zu\r\n"
                        "Content-Length: %zu\r\n\r\n", reported, total - 1u, total, total - first);
    } else if (job == 4) {
        head = snprintf(ctx->response, sizeof(ctx->response),
                        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n");
        int count = snprintf(ctx->response + head, sizeof(ctx->response) - (size_t)head,
                             "%zx\r\n%s\r\n0\r\nStatus: ok\r\n\r\n", total, payload);
        assert(count > 0 && (size_t)(head + count) < sizeof(ctx->response));
        head += count;
        bytes = 0;
    } else {
        head = snprintf(ctx->response, sizeof(ctx->response),
                        "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n", total);
    }
    assert(head > 0 && (size_t)head + bytes < sizeof(ctx->response));
    memcpy(ctx->response + head, payload + first, bytes);
    ctx->offset = 0;
    ctx->used = (size_t)head + bytes;
    ctx->response_ready_at = now + response_delay_us;
    ctx->inflight = 1;
    ++active;
    if (active > peak) peak = active;
    return (int)len;
}

int tls_recv_poll(struct tls_context *ctx, void *buf, size_t len) {
    if (now < ctx->response_ready_at) return TLS_WOULD_BLOCK;
    if (ctx->offset == ctx->used) return ctx->disconnect ? -1 : TLS_WOULD_BLOCK;
    if (len > 11u) len = 11u; /* split header lines and body at different boundaries */
    if (len > ctx->used - ctx->offset) len = ctx->used - ctx->offset;
    memcpy(buf, ctx->response + ctx->offset, len);
    ctx->offset += len;
    if (ctx->offset == ctx->used) end_response(ctx);
    return (int)len;
}

/* The URL helpers also link the legacy HTTP redirect wrapper. */
int http_request_observed(const struct http_request *request, struct http_response *response,
                          http_progress_fn progress, void *context) {
    (void)request; (void)response; (void)progress; (void)context;
    assert(!"parallel downloads must use cooperative HTTPS");
    return -1;
}

const char *http_find_header(const struct http_response *response, const char *name) {
    (void)response; (void)name;
    assert(!"legacy HTTP redirect path must stay unused");
    return NULL;
}

static int reset(void *context) {
    struct staging *st = context;
    st->bytes = 0;
    ++st->resets;
    return 0;
}
static int write_bytes(void *context, const uint8_t *data, size_t len) {
    struct staging *st = context;
    assert(st->bytes + len <= sizeof(st->data));
    memcpy(st->data + st->bytes, data, len);
    st->bytes += len;
    return 0;
}
static int finish(void *context, int keep) {
    struct staging *st = context;
    st->kept = keep;
    if (!keep) st->bytes = 0;
    return 0;
}
static void status(void *context, enum capypkg_fetch_state state, size_t received, size_t total) {
    struct staging *st = context;
    assert((state == CAPYPKG_FETCH_FAILED || received == st->bytes) &&
           (total == 0 || total >= received));
    if (state == CAPYPKG_FETCH_RETRYING) {
        ++st->retries;
        st->retry_at = now;
    }
    if (retry_fixture && state == CAPYPKG_FETCH_CONNECTING && st->retries) {
        uint64_t delay = 1000000u << (st->retries - 1u);
        assert(now - st->retry_at >= delay && now - st->retry_at < delay + 1000u);
    }
}

static void run(unsigned workers, unsigned expected_peak) {
    const struct capypkg_fetch_ops ops = {reset, write_bytes, finish, status};
    char urls[JOB_COUNT][64];
    char digest_hex[65];
    char bad_digest[65];
    uint8_t digest[32];
    struct staging stages[JOB_COUNT] = {0};
    struct capypkg_fetch_job jobs[JOB_COUNT] = {{0}};
    sha256_hash((const uint8_t *)payload, sizeof(payload) - 1u, digest);
    sha256_hex(digest, digest_hex);
    strcpy(bad_digest, digest_hex);
    bad_digest[0] = digest_hex[0] == '0' ? '1' : '0';
    memset(requests, 0, sizeof(requests));
    memset(resumed, 0, sizeof(resumed));
    peak = connections = 0;

    for (int i = 0; i < JOB_COUNT; ++i) {
        snprintf(urls[i], sizeof(urls[i]), "https://127.0.0.1/%d", i);
        jobs[i].url = urls[i];
        jobs[i].sha256 = i == 3 ? bad_digest : digest_hex;
        jobs[i].expected_bytes = sizeof(payload) - 1u;
        jobs[i].context = &stages[i];
    }
    capypkg_fetch_pool_run(jobs, JOB_COUNT, workers, NULL, &ops, NULL);
    assert(peak == expected_peak && active == 0);
    assert(connections < JOB_COUNT + 3u); /* at least one keep-alive reuse */
    for (int i = 0; i < JOB_COUNT; ++i) {
        if (i == 2 || i == 3) {
            assert(!stages[i].kept && stages[i].bytes == 0u);
            assert(jobs[i].result == (i == 2 ? CAPYPKG_ERR_FETCH : CAPYPKG_ERR_DIGEST));
        } else {
            assert(jobs[i].result == CAPYPKG_OK && stages[i].kept);
            assert(stages[i].bytes == sizeof(payload) - 1u);
            assert(memcmp(stages[i].data, payload, stages[i].bytes) == 0);
        }
    }
    assert(resumed[0] == 1u && resumed[1] == 1u && resumed[2] == 1u);
    assert(stages[0].resets == 1u && stages[1].resets == 2u);
    assert(stages[0].retries == 1u && stages[1].retries == 1u);
}

static void run_delayed_retry(int exhaust) {
    const struct capypkg_fetch_ops ops = {reset, write_bytes, finish, status};
    uint8_t digest[SHA256_DIGEST_SIZE];
    char hex[CAPYPKG_SHA256_HEX_MAX];
    struct staging stage = {0};
    const size_t size = sizeof(payload) - 1u;
    sha256_hash((const uint8_t *)payload, size, digest);
    sha256_hex(digest, hex);
    struct capypkg_fetch_job job = {
        .url = "https://127.0.0.1/0", .sha256 = hex, .expected_bytes = size, .context = &stage,
    };
    retry_fixture = 1;
    exhaust_retries = exhaust;
    requests[0] = resumed[0] = 0;
    capypkg_fetch_pool_run(&job, 1, 0, NULL, &ops, NULL);
    assert(requests[0] == 4 && resumed[0] == 1 && stage.retries == 3 && stage.resets == 2);
    if (exhaust) {
        assert(job.result == CAPYPKG_ERR_FETCH && !stage.kept && stage.bytes == 0);
    } else {
        assert(job.result == CAPYPKG_OK && stage.kept && stage.bytes == size);
        assert(memcmp(stage.data, payload, size) == 0);
    }
}

static uint64_t measure_downloads(size_t batch_size, unsigned expected_peak) {
    const struct capypkg_fetch_ops ops = {reset, write_bytes, finish, status};
    const size_t size = sizeof(payload) - 1u;
    char urls[JOB_COUNT][64];
    char digest_hex[CAPYPKG_SHA256_HEX_MAX];
    uint8_t digest[SHA256_DIGEST_SIZE];
    struct staging stages[JOB_COUNT] = {0};
    struct capypkg_fetch_job jobs[JOB_COUNT] = {{0}};
    sha256_hash((const uint8_t *)payload, size, digest);
    sha256_hex(digest, digest_hex);
    memset(requests, 0, sizeof(requests));
    memset(resumed, 0, sizeof(resumed));
    peak = 0;

    for (size_t i = 0; i < JOB_COUNT; ++i) {
        snprintf(urls[i], sizeof(urls[i]), "https://127.0.0.1/%zu", i);
        jobs[i].url = urls[i];
        jobs[i].sha256 = digest_hex;
        jobs[i].expected_bytes = size;
        jobs[i].context = &stages[i];
    }

    /* Mock one request RTT before any response bytes. TCP connect and the TLS
       handshake complete without injected delay in both runs. */
    response_delay_us = RESPONSE_DELAY_US;
    uint64_t start = now;
    for (size_t i = 0; i < JOB_COUNT; i += batch_size) {
        capypkg_fetch_pool_run(jobs + i, batch_size, 0, NULL, &ops, NULL);
    }
    uint64_t elapsed = now - start;
    response_delay_us = 0;

    assert(peak == expected_peak && active == 0);
    for (size_t i = 0; i < JOB_COUNT; ++i) {
        assert(requests[i] == 1 && resumed[i] == 0);
        assert(jobs[i].result == CAPYPKG_OK && stages[i].kept && stages[i].bytes == size);
        assert(memcmp(stages[i].data, payload, size) == 0);
    }
    return elapsed;
}

int main(void) {
    run(0, CAPYPKG_FETCH_WORKERS_DEFAULT);
    run(2, 2);
    run(6, 6);
    uint64_t serial = measure_downloads(1, 1);
    uint64_t parallel = measure_downloads(JOB_COUNT, 4);
    assert(serial * 2u >= parallel * 5u);
    printf("[ok] %d jobs, %u us simulated RTT: serial=%" PRIu64
           " us, 4 workers=%" PRIu64 " us, speedup=%.2fx\n",
           JOB_COUNT, RESPONSE_DELAY_US, serial, parallel, (double)serial / parallel);
    run_delayed_retry(0);
    run_delayed_retry(1);
    puts("[ok] four attempts with 1/2/4 s backoff, Range reset on 416 and failed staging discarded");
    puts("[ok] four default workers, configurable concurrency, Range, fallback, chunking and digest isolation");
    return 0;
}
