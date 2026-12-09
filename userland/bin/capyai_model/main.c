#include <capylibc/capylibc.h>

#include "capy_functiongemma.h"
#include "capy_functiongemma_lexical.h"
#include "capy_functiongemma_math.h"
#include "services/capyai_model_store.h"
#include "services/capyai_model_worker.h"

#define CAPYAI_FG_PIPE_CHUNK (64u * 1024u)

_Static_assert(sizeof(struct capyai_fg_wire_frame) == 28, "Model worker frame size differs");
_Static_assert(CAPYAI_FG_LEXICAL_BINS + CAPYAI_FG_LEXICAL_FLAGS == CAPY_FG_LEXICAL,
               "Model features differ from the trained selector");

/* These pages belong to the worker's address space. They do not expand the
 * update payload or require a large contiguous kernel allocation. */
static _Alignas(16) uint8_t workspace[12 * 1024 * 1024];
static uint8_t tokenizer[CAPY_FG_TOKENIZER_BYTES];
static uint8_t selector[CAPY_FG_SELECTOR_BYTES];
#define LAYER_CACHE_BYTES (CAPY_FG_MODEL_BYTES - CAPY_FG_LAYER_DATA_OFFSET)
#ifdef UNIT_TEST
static uint8_t layer_weights[LAYER_CACHE_BYTES];
#else
#define layer_weights ((uint8_t *)(uintptr_t)CAPYAI_FG_CACHE_VADDR)
#endif
static int assets_loaded;

static int read_full(void *out, size_t bytes)
{
    uint8_t *p = out;
    size_t done = 0;
    while (done < bytes) {
        const size_t remaining = bytes - done;
        const size_t chunk = remaining < CAPYAI_FG_PIPE_CHUNK ? remaining : CAPYAI_FG_PIPE_CHUNK;
        long count = capy_read(0, p + done, chunk);
        if (count <= 0)
            return count == 0 && done == 0 ? 1 : -1;
        done += (size_t)count;
    }
    return 0;
}

static int write_full(const void *data, size_t bytes)
{
    const uint8_t *p = data;
    while (bytes) {
        long count = capy_write(1, p, bytes);
        if (count <= 0)
            return -1;
        p += (size_t)count;
        bytes -= (size_t)count;
    }
    return 0;
}

static int read_component(uint32_t id, enum capyai_fg_component component,
                          uint32_t offset, void *out, size_t bytes)
{
    const struct capyai_fg_wire_frame frame = {
        CAPYAI_FG_WIRE_VERSION, CAPYAI_FG_WIRE_ASSET_READ, id,
        (uint32_t)component, offset, (uint32_t)bytes, 0,
    };
    uint32_t status;
    if (write_full(&frame, sizeof(frame)) != 0 ||
        read_full(&status, sizeof(status)) != 0 || status != 0)
        return -1;
    return read_full(out, bytes) == 0 ? 0 : -1;
}

static int read_weights(void *context, uint32_t offset, void *out, size_t bytes)
{
    const uint32_t id = *(const uint32_t *)context;
    if (offset >= CAPY_FG_LAYER_DATA_OFFSET) {
        if (!assets_loaded || offset > CAPY_FG_MODEL_BYTES || bytes > CAPY_FG_MODEL_BYTES - offset)
            return -1;
        __builtin_memcpy(out, layer_weights + (offset - CAPY_FG_LAYER_DATA_OFFSET), bytes);
        return 0;
    }
    return read_component(id, CAPYAI_FG_WEIGHTS, offset, out, bytes);
}

static int load_assets(uint32_t id)
{
    if (assets_loaded)
        return 0;
#ifndef UNIT_TEST
    /* The pipe syscall validates present user pages before copying. */
    for (size_t page = 0; page < LAYER_CACHE_BYTES; page += 4096)
        ((volatile uint8_t *)layer_weights)[page] = 0;
#endif
    if (read_component(id, CAPYAI_FG_TOKENIZER, 0, tokenizer, sizeof(tokenizer)) != 0 ||
        read_component(id, CAPYAI_FG_SELECTOR, 0, selector, sizeof(selector)) != 0 ||
        read_component(id, CAPYAI_FG_WEIGHTS, CAPY_FG_LAYER_DATA_OFFSET,
                       layer_weights, LAYER_CACHE_BYTES) != 0)
        return -1;
    assets_loaded = 1;
    return 0;
}

static int normalize_features(const int16_t *bins, uint32_t flags, float *values)
{
    float square_sum = 0.0f;
    for (size_t i = 0; i < CAPYAI_FG_LEXICAL_BINS; ++i) {
        const int value = bins[i];
        if (value < -(int)(5 * CAPY_FG_FOLD_BYTES) || value > (int)(5 * CAPY_FG_FOLD_BYTES))
            return -1;
        const float bin = (float)value;
        values[i] = bin;
        square_sum += bin * bin;
    }
    const float scale = square_sum != 0.0f ? 2.0f / fg_sqrt(square_sum) : 0.0f;
    for (size_t i = 0; i < CAPYAI_FG_LEXICAL_BINS; ++i)
        values[i] *= scale;
    for (size_t i = 0; i < CAPYAI_FG_LEXICAL_FLAGS; ++i)
        values[CAPYAI_FG_LEXICAL_BINS + i] = (float)((flags >> i) & 1u);
    return 0;
}

static int rank_labels(uint32_t request, uint32_t flags, const int16_t *bins,
                       const char *text, size_t bytes, uint8_t *rank)
{
    uint32_t ids[CAPY_FG_TOKENS_MAX];
    size_t tokens;
    float features[CAPY_FG_LEXICAL], dense[CAPY_FG_HIDDEN], scores[CAPY_FG_MODEL_LABELS];
    if (normalize_features(bins, flags, features) != 0 || load_assets(request) != 0 ||
        capy_fg_tokenize(tokenizer, sizeof(tokenizer), text, bytes, ids, &tokens) != 0 ||
        capy_fg_encode(read_weights, &request, ids, tokens, workspace, sizeof(workspace), dense) != 0 ||
        capy_fg_score(selector, sizeof(selector), dense, features, scores) != 0)
        return -1;
    for (size_t i = 0; i < CAPY_FG_MODEL_LABELS; ++i) {
        size_t pos = i;
        while (pos > 0 && scores[rank[pos - 1]] < scores[i]) {
            rank[pos] = rank[pos - 1];
            pos--;
        }
        rank[pos] = (uint8_t)i;
    }
    return 0;
}

int main(void)
{
    if (capy_fg_workspace_bytes() > sizeof(workspace))
        return 1;
    for (;;) {
        struct capyai_fg_wire_frame request;
        int rc = read_full(&request, sizeof(request));
        if (rc != 0)
            return rc == 1 ? 0 : 1;
        if (request.version != CAPYAI_FG_WIRE_VERSION ||
            request.component != 0 || request.offset != 0)
            return 1;
        if (request.kind == CAPYAI_FG_WIRE_WARMUP) {
            if (request.bytes != 0 || request.flags != 0)
                return 1;
            rc = load_assets(request.request_id);
            const struct capyai_fg_wire_frame reply = {
                CAPYAI_FG_WIRE_VERSION,
                rc == 0 ? CAPYAI_FG_WIRE_WARMUP_OK : CAPYAI_FG_WIRE_REJECTED,
                request.request_id, 0, 0, 0, 0,
            };
            if (write_full(&reply, sizeof(reply)) != 0)
                return 1;
            continue;
        }
        if (request.kind != CAPYAI_FG_WIRE_REQUEST ||
            request.bytes == 0 || request.bytes > CAPY_FG_TEXT_MAX ||
            request.flags >> CAPYAI_FG_LEXICAL_FLAGS)
            return 1;
        int16_t bins[CAPYAI_FG_LEXICAL_BINS];
        char text[CAPY_FG_TEXT_MAX];
        uint8_t rank[CAPY_FG_MODEL_LABELS];
        if (read_full(bins, sizeof(bins)) != 0 || read_full(text, request.bytes) != 0)
            return 1;
        rc = rank_labels(request.request_id, request.flags, bins, text, request.bytes, rank);
        const struct capyai_fg_wire_frame result = {
            CAPYAI_FG_WIRE_VERSION,
            rc == 0 ? CAPYAI_FG_WIRE_RANKING : CAPYAI_FG_WIRE_REJECTED,
            request.request_id, 0, 0, rc == 0 ? sizeof(rank) : 0, 0,
        };
        if (write_full(&result, sizeof(result)) != 0 ||
            (rc == 0 && write_full(rank, sizeof(rank)) != 0))
            return 1;
    }
}
