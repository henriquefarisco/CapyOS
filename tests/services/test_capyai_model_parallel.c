#define _POSIX_C_SOURCE 200809L

#include "arch/x86_64/timebase.h"
#include "auth/session.h"
#include "fs/buffer.h"
#include "fs/capyfs.h"
#include "fs/capyfs_v3.h"
#include "fs/vfs.h"
#include "kernel/log/klog.h"
#include "net/https_stream.h"
#include "services/capyai_model_store.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct capyai_fg_asset {
    const char *path;
    uint32_t bytes;
    char sha256[65];
};
#include "functiongemma_fixture_catalog.h"

#define PART_COUNT (sizeof(capyai_fg_assets) / sizeof(capyai_fg_assets[0]))
#define RESUME_AT (96u * 1024u + 13u)
#define CORRUPT_PART 2u
#define IGNORE_RANGE_PART 3u
#define RESTART_AT (70u * 1024u + 19u)

_Static_assert(PART_COUNT == 149, "test catalog must cover all model slots");

static unsigned requests[PART_COUNT];
static unsigned active, peak, resumed, restarted;
static uint64_t clock_us;
static int corrupt = 1;

struct https_stream {
    size_t part, cursor, cut;
    int inflight, headers, drop;
    uint8_t data[16384];
};

void *kalloc(size_t bytes) { return malloc(bytes); }
void kfree(void *ptr) { free(ptr); }
struct session_context *session_active(void) { return NULL; }
const struct user_record *session_user(const struct session_context *ctx) { (void)ctx; return NULL; }
void klog(int level, const char *msg) { (void)level; (void)msg; }
void klog_hex(int level, const char *msg, uint64_t n) { (void)level; (void)msg; (void)n; }

uint64_t x64_timebase_now_us(void) { return clock_us; }
void x64_timebase_wait_us(uint64_t delay) { clock_us += delay; }
int net_stack_poll(void) { return 0; }

struct https_stream *https_stream_create(const struct tls_config *config)
{
    (void)config;
    return calloc(1, sizeof(struct https_stream));
}

void https_stream_cancel(struct https_stream *stream)
{
    if (stream->inflight) {
        assert(active);
        --active;
        stream->inflight = 0;
    }
}

void https_stream_destroy(struct https_stream *stream)
{
    https_stream_cancel(stream);
    free(stream);
}

int https_stream_start(struct https_stream *stream, const char *url, size_t offset)
{
    size_t part;
    assert(!stream->inflight && sscanf(url, "https://test.invalid/%zu", &part) == 1);
    assert(part < PART_COUNT);
    stream->part = part;
    stream->cursor = offset;
    stream->headers = 0;
    stream->inflight = 1;
    stream->drop = (part == 0u || part == IGNORE_RANGE_PART) && requests[part] == 0u;
    stream->cut = part == 0u ? RESUME_AT : RESTART_AT;
    ++requests[part];
    if (offset) {
        if (part == IGNORE_RANGE_PART) {
            assert(offset == RESTART_AT);
            stream->cursor = 0; /* Full 200 response ignored the Range header. */
            ++restarted;
        } else {
            assert(part == 0u && offset == RESUME_AT);
            ++resumed;
        }
    }
    if (++active > peak) peak = active;
    return 0;
}

enum https_stream_event https_stream_poll(struct https_stream *stream,
                                         struct https_stream_event_data *event)
{
    const size_t total = capyai_fg_assets[stream->part].bytes;
    if (!stream->headers) {
        stream->headers = 1;
        *event = (struct https_stream_event_data){ .total = total, .offset = stream->cursor };
        return HTTPS_STREAM_HEADERS;
    }
    if (stream->drop && stream->cursor == stream->cut) return HTTPS_STREAM_RETRY;
    if (stream->cursor == total) {
        https_stream_cancel(stream);
        return HTTPS_STREAM_DONE;
    }
    size_t bytes = (stream->drop ? stream->cut : total) - stream->cursor;
    if (bytes > sizeof(stream->data)) bytes = sizeof(stream->data);
    for (size_t i = 0; i < bytes; ++i)
        stream->data[i] = (uint8_t)(stream->part + stream->cursor + i);
    if (corrupt && stream->part == CORRUPT_PART && !stream->cursor) stream->data[0] ^= 1u;
    stream->cursor += bytes;
    *event = (struct https_stream_event_data){ .data = stream->data, .length = bytes };
    return HTTPS_STREAM_DATA;
}

static int disk_read(void *ctx, uint32_t block, void *out)
{
    int fd = *(const int *)ctx;
    return pread(fd, out, CAPYFS_BLOCK_SIZE, (off_t)block * CAPYFS_BLOCK_SIZE) ==
           CAPYFS_BLOCK_SIZE ? 0 : -1;
}

static int disk_write(void *ctx, uint32_t block, const void *in)
{
    int fd = *(const int *)ctx;
    return pwrite(fd, in, CAPYFS_BLOCK_SIZE, (off_t)block * CAPYFS_BLOCK_SIZE) ==
           CAPYFS_BLOCK_SIZE ? 0 : -1;
}

static int disk_flush(void *ctx)
{
    return fsync(*(const int *)ctx);
}

static int part_url(void *ctx, const char *path, char *url, size_t capacity)
{
    (void)ctx;
    for (size_t i = 0; i < PART_COUNT; ++i) {
        if (strcmp(capyai_fg_assets[i].path, path) == 0) {
            int length = snprintf(url, capacity, "https://test.invalid/%zu", i);
            return length > 0 && (size_t)length < capacity ? 0 : -1;
        }
    }
    return -1;
}

static int embedded(void *ctx, const char *path, void *out, size_t capacity, size_t *bytes)
{
    const char *directory = ctx;
    const char *name;
    if (strcmp(path, "selector-full-v2/selector.json.part000") == 0)
        name = "selector.json";
    else if (strcmp(path, "selector-full-v2/selector.safetensors.part000") == 0)
        name = "selector.safetensors";
    else
        return 1;
    char filename[1024];
    int length = snprintf(filename, sizeof(filename), "%s/%s", directory, name);
    assert(length > 0 && (size_t)length < sizeof(filename));
    FILE *file = fopen(filename, "rb");
    assert(file);
    *bytes = fread(out, 1u, capacity, file);
    assert(*bytes == capacity && fgetc(file) == EOF && !ferror(file));
    assert(fclose(file) == 0);
    return 0;
}

static void progress(size_t verified, size_t total, void *ctx)
{
    size_t *last = ctx;
    assert(verified >= *last && verified <= total && total == PART_COUNT);
    *last = verified;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const unsigned blocks = 640u * 1024u * 1024u / CAPYFS_BLOCK_SIZE;
    FILE *image = tmpfile();
    assert(image);
    static int fd;
    fd = fileno(image);
    assert(ftruncate(fd, (off_t)blocks * CAPYFS_BLOCK_SIZE) == 0);
    static const struct block_device_ops ops = {
        .read_block = disk_read, .write_block = disk_write, .flush = disk_flush,
    };
    /* VFS keeps its root mounted for the lifetime of the process. */
    static struct block_device disk;
    static struct super_block mount;
    disk = (struct block_device){"parallel model fixture", CAPYFS_BLOCK_SIZE, blocks, &fd, &ops};
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&disk, blocks, NULL) == 0);
    assert(mount_capyfs(&disk, &mount) == 0);
    assert(vfs_mount_root(&mount) == 0);
    assert(vfs_create("/system", VFS_MODE_DIR, NULL) == 0);

    const size_t capacity = capyai_fg_store_buffer_bytes();
    uint8_t *buffer = malloc(capacity);
    assert(buffer);
    const struct capyai_fg_https_source source = {
        .url = part_url, .embedded = embedded, .ctx = argv[1], .workers = 4,
    };
    size_t verified = 0;
    assert(capyai_fg_store_stage_https(&source, buffer, capacity, progress, NULL, &verified) ==
           CAPYAI_FG_STAGE_INTEGRITY);
    assert(active == 0u && peak == 4u && resumed == 1u && restarted == 1u);
    assert(verified == PART_COUNT - 1u && !capyai_fg_store_ready());
    struct capyai_fg_store_reader reader;
    assert(capyai_fg_store_open(&reader, buffer, capacity) != 0);
    puts("[ok] corrupt chunk prevents activation; four overlapped, one resumed, one restarted");

    unsigned snapshot[PART_COUNT];
    memcpy(snapshot, requests, sizeof(snapshot));
    corrupt = 0;
    verified = 0;
    assert(capyai_fg_store_stage_https(&source, buffer, capacity, progress, NULL, &verified) ==
           CAPYAI_FG_STAGE_OK);
    assert(verified == PART_COUNT && capyai_fg_store_ready());
    for (size_t i = 0; i < PART_COUNT; ++i)
        assert(requests[i] == snapshot[i] + (i == CORRUPT_PART));
    puts("[ok] retry downloaded only the corrupt chunk and sealed all 149");

    uint8_t first[64];
    assert(capyai_fg_store_open(&reader, buffer, capacity) == 0);
    assert(capyai_fg_store_read(&reader, CAPYAI_FG_WEIGHTS, 0, first, sizeof(first)) == 0);
    for (size_t i = 0; i < sizeof(first); ++i) assert(first[i] == (uint8_t)(CAPY_FG_WEIGHTS_FIRST + i));
    assert(capyai_fg_store_read(&reader, CAPYAI_FG_SELECTOR, 0, first, sizeof(first)) == 0);
    free(buffer);
    assert(fclose(image) == 0);
    return 0;
}
