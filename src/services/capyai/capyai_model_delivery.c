/* Initial installation and an updated kernel use the same pinned bundle. */
#include "services/capyai_model_store.h"

#include "auth/session.h"
#include "drivers/timer/pit.h"
#include "fs/vfs.h"
#include "memory/kmem.h"
#include "net/http.h"
#include "services/capyai.h"
#include "services/install_profile.h"

#include <string.h>

#ifdef CAPYOS_FUNCTIONGEMMA_SMOKE
#include "drivers/serial/serial_com1.h"

static void trace_time(const char *asset, uint32_t ticks)
{
    char number[11];
    size_t end = sizeof(number) - 1;
    number[end] = '\0';
    do {
        number[--end] = '0' + ticks % 10;
        ticks /= 10;
    } while (ticks);
    com1_puts("[capyai-model] ");
    com1_puts(asset);
    com1_puts(" transfer ticks=");
    com1_puts(number + end);
    com1_puts("\r\n");
}
#endif

static const char bundle_base[] = CAPYAI_FG_BUNDLE_BASE;

struct fg_delivery_ctx {
    unsigned requests;
    size_t cur_part;
    size_t total_parts;
    size_t cur_part_bytes;
    capyai_fg_progress_fn progress;
    capyai_fg_detail_progress_fn detail;
    void *user_ctx;
};

static int same_text(const char *left, const char *right)
{
    size_t bytes = strlen(left);
    return bytes == strlen(right) && memcmp(left, right, bytes) == 0;
}

static void delivery_progress_forward(size_t verified, size_t total, void *ctx)
{
    struct fg_delivery_ctx *dctx = ctx;
    if (!dctx) return;
    dctx->cur_part = verified;
    dctx->total_parts = total;
    if (dctx->progress) {
        dctx->progress(verified, total, dctx->user_ctx);
    }
}

static void delivery_detail_forward(size_t part, size_t total_parts,
                                    enum capyai_fg_stage_phase phase,
                                    size_t cur_bytes, size_t total_bytes,
                                    void *ctx)
{
    struct fg_delivery_ctx *dctx = ctx;
    if (!dctx) return;
    dctx->cur_part = part;
    dctx->total_parts = total_parts;
    if (total_bytes > 0u) dctx->cur_part_bytes = total_bytes;
    if (dctx->detail) {
        dctx->detail(part, total_parts, phase, cur_bytes, total_bytes,
                     dctx->user_ctx);
    }
}

static void delivery_http_progress(size_t received, size_t total, void *ctx)
{
    struct fg_delivery_ctx *dctx = ctx;
    if (!dctx || !dctx->detail) return;
    size_t effective_total = total ? total : dctx->cur_part_bytes;
    dctx->detail(dctx->cur_part, dctx->total_parts, CAPYAI_FG_PHASE_DOWNLOAD,
                 received, effective_total, dctx->user_ctx);
}

static int fetch_part(void *ctx, const char *asset, void *out,
                      size_t capacity, size_t *bytes)
{
#ifndef UNIT_TEST
    extern const uint8_t _binary_selector_json_start[], _binary_selector_json_end[];
    extern const uint8_t _binary_selector_safetensors_start[], _binary_selector_safetensors_end[];
    const uint8_t *start = NULL, *end = NULL;
    if (same_text(asset, "selector-full-v2/selector.json.part000")) {
        start = _binary_selector_json_start;
        end = _binary_selector_json_end;
    } else if (same_text(asset, "selector-full-v2/selector.safetensors.part000")) {
        start = _binary_selector_safetensors_start;
        end = _binary_selector_safetensors_end;
    }
    if (start) {
        const size_t size = (uintptr_t)end - (uintptr_t)start;
        if (size > capacity) return -1;
        memcpy(out, start, size);
        *bytes = size;
        return 0;
    }
#endif
    char url[320];
    const size_t path_size = strlen(asset);
    const size_t base_size = sizeof(bundle_base) - 1;
    if (!base_size || base_size + path_size >= sizeof(url))
        return -1;
    memcpy(url, bundle_base, base_size);
    /* GitHub release assets use flat names. Their authenticated catalogue
     * paths are layout-independent. The publisher applies the same mapping. */
    for (size_t i = 0; i < path_size; ++i)
        url[base_size + i] = asset[i] == '/' ? '-' : asset[i];
    url[base_size + path_size] = '\0';
    struct fg_delivery_ctx *dctx = ctx;
    http_progress_fn http_cb = (dctx && dctx->detail) ? delivery_http_progress : NULL;
    void *http_ctx = http_cb ? dctx : NULL;
#ifdef CAPYOS_FUNCTIONGEMMA_SMOKE
    const uint64_t started_tick = pit_ticks();
    const int rc = base_size >= 7 && memcmp(bundle_base, "http://", 7) == 0
                 ? http_download_progress(url, out, capacity, bytes, http_cb, http_ctx)
                 : http_download_https_progress(url, out, capacity, bytes, http_cb, http_ctx);
    if (dctx && ++dctx->requests <= 2)
        trace_time(asset, (uint32_t)(pit_ticks() - started_tick));
#else
    const int rc = http_download_https_progress(url, out, capacity, bytes,
                                                http_cb, http_ctx);
#endif
    return rc;
}

static int valid_origin(void)
{
    const size_t length = sizeof(bundle_base) - 1;
    if (!length || bundle_base[length - 1] != '/')
        return 0;
#ifdef CAPYOS_FUNCTIONGEMMA_SMOKE
    static const char fixture[] = "http://10.0.2.2:18082/";
    if (sizeof(bundle_base) == sizeof(fixture) && memcmp(bundle_base, fixture, sizeof(fixture)) == 0)
        return 1;
#endif
    return length > 8 && memcmp(bundle_base, "https://", 8) == 0;
}

int capyai_fg_delivery_profile_allows(const char *profile_text,
                                      size_t profile_len)
{
    struct install_profile profile;
    if (!profile_text || profile_len == 0u)
        return 0;
    if (install_profile_parse(profile_text, profile_len, &profile) !=
            INSTALL_PROFILE_OK ||
        !profile.valid) {
        return 0;
    }
    if (profile.kind == INSTALL_PROFILE_FULL)
        return 1;
    if (profile.kind == INSTALL_PROFILE_CUSTOM) {
        size_t cursor = 0u;
        char token[INSTALL_PROFILE_NAME_MAX];
        while (install_profile_install_list_next(profile.install_list, &cursor,
                                                 token, sizeof(token)) == 0) {
            if (same_text(token, CAPYAI_MODULE_NAME))
                return 1;
        }
    }
    return 0;
}

/* Caller must already hold system principal (session_active() == NULL). */
static int delivery_enabled_by_vfs_profile(void)
{
    char buffer[1024];
    struct vfs_stat st;
    struct file *file;
    long got;
    if (vfs_stat_path(INSTALL_PROFILE_PATH, &st) != 0 ||
        st.mode != VFS_MODE_FILE || st.uid != 0 ||
        st.size == 0u || st.size >= sizeof(buffer)) {
        return 0;
    }
    file = vfs_open(INSTALL_PROFILE_PATH, VFS_OPEN_READ);
    if (!file)
        return 0;
    got = vfs_read(file, buffer, sizeof(buffer) - 1u);
    vfs_close(file);
    if (got <= 0 || (uint64_t)got != st.size)
        return 0;
    buffer[(size_t)got] = '\0';
    return capyai_fg_delivery_profile_allows(buffer, (size_t)got);
}

int capyai_fg_install_model_observed(capyai_fg_progress_fn progress,
                                     capyai_fg_detail_progress_fn detail,
                                     void *ctx)
{
    if (!valid_origin()) return CAPYAI_FG_STAGE_INVALID;
    const size_t capacity = capyai_fg_store_buffer_bytes();
    void *buffer = kalloc(capacity);
    if (!buffer) return CAPYAI_FG_STAGE_STORAGE;
    struct fg_delivery_ctx dctx;
    memset(&dctx, 0, sizeof(dctx));
    dctx.progress = progress;
    dctx.detail = detail;
    dctx.user_ctx = ctx;
    int rc = capyai_fg_store_stage_observed(
        fetch_part, &dctx, buffer, capacity,
        progress ? delivery_progress_forward : NULL,
        detail ? delivery_detail_forward : NULL, &dctx);
    kfree(buffer);
    return rc;
}

int capyai_fg_install_model(capyai_fg_progress_fn progress, void *ctx)
{
    return capyai_fg_install_model_observed(progress, NULL, ctx);
}

int capyai_fg_delivery_needs_prelogin_stage(void)
{
    if (!valid_origin())
        return 0;
    struct vfs_stat setup;
    struct session_context *previous = session_active();
    session_set_active(NULL);
    const int installed = vfs_stat_path("/system/first-run.done", &setup) == 0 &&
                          setup.mode == VFS_MODE_FILE && setup.uid == 0;
    const int ready = installed && capyai_fg_store_ready();
    const int allowed = installed && !ready && delivery_enabled_by_vfs_profile();
    session_set_active(previous);
    return (installed && !ready && allowed) ? 1 : 0;
}

void capyai_fg_delivery_poll(void)
{
    /* Post-boot background AI delivery retired: FunctionGemma is provisioned
     * synchronously during first-boot setup (and before login if needed). */
}
