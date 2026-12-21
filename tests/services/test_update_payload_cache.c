#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "services/update_payload_cache.h"

#define CACHE_SLOTS (1u + UPDATE_CACHE_MAX_PARTS)
static uint8_t *files[CACHE_SLOTS];
static size_t sizes[CACHE_SLOTS];
static int failed_write = -1, writes, errors;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "cache line %d: %s\n", __LINE__, #c); ++errors; } } while (0)

static int index_of(const char *path) {
    static const char base[] = "/system/update/payload.bin";
    static const char pfx[] = "/system/update/payload.bin.part";
    if (!path) return -1;
    if (strcmp(path, base) == 0) return 0;
    if (strncmp(path, pfx, sizeof(pfx) - 1u) == 0) {
        const char *num = path + sizeof(pfx) - 1u;
        unsigned long idx = 0ul;
        if (!*num) return -1;
        while (*num) {
            if (*num < '0' || *num > '9') return -1;
            idx = idx * 10ul + (unsigned long)(*num - '0');
            if (idx >= UPDATE_CACHE_MAX_PARTS) return -1;
            ++num;
        }
        return (int)(1u + idx);
    }
    return -1;
}
static int read_file(const char *path, uint8_t *out, size_t cap, size_t *len) {
    int i = index_of(path);
    if (i < 0 || !files[i] || sizes[i] > cap) return -1;
    memcpy(out, files[i], sizes[i]);
    *len = sizes[i];
    return 0;
}
static int remove_file(const char *path) {
    int i = index_of(path);
    if (i < 0) return -1;
    free(files[i]); files[i] = NULL; sizes[i] = 0;
    return 0;
}
static int write_file(const char *path, const uint8_t *bytes, size_t len) {
    int i = index_of(path);
    CHECK(len <= UPDATE_CACHE_SINGLE_BYTES);
    if (i < 0 || writes++ == failed_write || len > UPDATE_CACHE_SINGLE_BYTES) return -1;
    uint8_t *copy = malloc(len);
    if (!copy) return -1;
    memcpy(copy, bytes, len);
    free(files[i]); files[i] = copy; sizes[i] = len;
    return 0;
}
static const struct update_cache_io io = {read_file, write_file, remove_file};

int main(void) {
    static const char *const base_path = "/system/update/payload.bin";
    static const char *const part1_path = "/system/update/payload.bin.part1";
    const size_t maximum = UPDATE_AGENT_PAYLOAD_MAX_BYTES;
    uint8_t *input = malloc(maximum), *output = malloc(maximum);
    if (!input || !output) { free(input); free(output); return 1; }
    for (size_t i = 0; i < maximum; ++i) input[i] = (uint8_t)(i * 61u + 13u);
    const size_t lengths[] = {1, UPDATE_CACHE_SINGLE_BYTES,
        UPDATE_CACHE_SINGLE_BYTES + 1, 7400072, UPDATE_AGENT_PAYLOAD_MAX_BYTES};
    for (size_t k = 0; k < sizeof(lengths) / sizeof(lengths[0]); ++k) {
        size_t size = lengths[k], got = 0;
        CHECK(update_cache_write(&io, base_path, input, size) == 0);
        CHECK(update_cache_read(&io, base_path, output, maximum, &got) == 0);
        CHECK(got == size && memcmp(input, output, size) == 0);
        CHECK(sizes[0] == (size <= UPDATE_CACHE_SINGLE_BYTES ? size : UPDATE_CACHE_DESCRIPTOR_BYTES));
        CHECK(update_cache_read(&io, base_path, output, size - 1, &got) != 0);
        CHECK(got == 0);
    }
    CHECK(update_cache_write(&io, base_path, input, 0) != 0);
    CHECK(update_cache_write(&io, base_path, input, maximum + 1) != 0);
    CHECK(update_cache_write(&io, "/system/update/../other", input, maximum) != 0);
    CHECK(update_cache_remove(&io, "/Music/user.ogg") != 0);
    CHECK(update_cache_write(&io, base_path, input, maximum) == 0);
    uint8_t descriptor[UPDATE_CACHE_DESCRIPTOR_BYTES];
    memcpy(descriptor, files[0], sizeof(descriptor));
    const unsigned changed[] = {8, 11, 12, 15, 16, 19};
    for (size_t k = 0; k < sizeof(changed) / sizeof(changed[0]); ++k) {
        size_t got = 0;
        files[0][changed[k]] ^= 0x80;
        CHECK(update_cache_read(&io, base_path, output, maximum, &got) != 0);
        CHECK(got == 0);
        memcpy(files[0], descriptor, sizeof(descriptor));
    }
    size_t got = 0;
    sizes[0]--;
    CHECK(update_cache_read(&io, base_path, output, maximum, &got) != 0);
    sizes[0]++;
    sizes[2]--;
    CHECK(update_cache_read(&io, base_path, output, maximum, &got) != 0);
    sizes[2] += 2;
    CHECK(update_cache_read(&io, base_path, output, maximum, &got) != 0);
    sizes[2]--;
    CHECK(remove_file(part1_path) == 0);
    CHECK(update_cache_read(&io, base_path, output, maximum, &got) != 0);
    for (int failure = 0; failure < 5; ++failure) {
        writes = 0; failed_write = failure;
        CHECK(update_cache_write(&io, base_path, input, maximum) != 0);
        CHECK(update_cache_read(&io, base_path, output, maximum, &got) != 0);
        for (unsigned i = 0; i < CACHE_SLOTS; ++i) CHECK(files[i] == NULL);
    }
    failed_write = -1;
    CHECK(update_cache_write(&io, base_path, input, maximum) == 0);
    CHECK(update_cache_write(&io, base_path, input, 1) == 0);
    for (unsigned i = 1; i < CACHE_SLOTS; ++i) CHECK(files[i] == NULL);
    CHECK(update_cache_remove(&io, base_path) == 0);
    CHECK(update_cache_remove(&io, base_path) == 0);
    free(input); free(output);
    if (!errors) puts("[ok] segmented cache: boundaries, exact bytes, malformed metadata, missing/truncated/oversized parts, write failures and cleanup");
    return errors != 0;
}
