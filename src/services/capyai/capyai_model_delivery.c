/* Initial installation and an updated kernel use the same pinned bundle. */
#include "services/capyai_model_store.h"

#include "auth/session.h"
#include "drivers/timer/pit.h"
#include "fs/vfs.h"
#include "memory/kmem.h"
#include "net/http.h"
#include "services/capyai.h"
#include "services/install_profile.h"
#include "services/capypkg_fetch_pool.h"
#include "security/tls.h"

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

#ifdef CAPYOS_FUNCTIONGEMMA_PARALLEL_SMOKE
#include "functiongemma_fixture_tls.h"
#endif

#ifndef CAPYOS_CAPYPKG_DOWNLOAD_WORKERS
#define CAPYOS_CAPYPKG_DOWNLOAD_WORKERS CAPYPKG_FETCH_WORKERS_DEFAULT
#endif

static const char bundle_base[] = CAPYAI_FG_BUNDLE_BASE;

static int same_text(const char *left, const char *right)
{
    size_t bytes = strlen(left);
    return bytes == strlen(right) && memcmp(left, right, bytes) == 0;
}

static int embedded_part(void *ctx, const char *asset, void *out,
                          size_t capacity, size_t *bytes)
{
    (void)ctx;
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
#else
    (void)asset; (void)out; (void)capacity; (void)bytes;
#endif
    return 1;
}

static int part_url(void *ctx, const char *asset, char *url, size_t capacity)
{
    (void)ctx;
    const size_t path_size = strlen(asset);
    const size_t base_size = sizeof(bundle_base) - 1;
    if (!base_size || base_size + path_size >= capacity) return -1;
    memcpy(url, bundle_base, base_size);
    /* Release assets are flat; the publisher applies the same mapping. */
    for (size_t i = 0; i < path_size; ++i)
        url[base_size + i] = asset[i] == '/' ? '-' : asset[i];
    url[base_size + path_size] = '\0';
    return 0;
}

#ifdef CAPYOS_FUNCTIONGEMMA_SMOKE
static int fetch_http_fixture(void *ctx, const char *asset, void *out,
                              size_t capacity, size_t *bytes)
{
    int local = embedded_part(NULL, asset, out, capacity, bytes);
    if (local <= 0) return local;
    char url[320];
    if (part_url(NULL, asset, url, sizeof(url))) return -1;
    unsigned *requests = ctx;
    const uint64_t started = pit_ticks();
    int rc = http_download(url, out, capacity, bytes);
    if (++*requests <= 2) trace_time(asset, (uint32_t)(pit_ticks() - started));
    return rc;
}
#endif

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
                                     void *ctx, const struct capypkg_fetch_observer *observer)
{
    if (!valid_origin()) return CAPYAI_FG_STAGE_INVALID;
    const size_t capacity = capyai_fg_store_buffer_bytes();
    void *buffer = kalloc(capacity);
    if (!buffer) return CAPYAI_FG_STAGE_STORAGE;
    int rc;
#ifdef CAPYOS_FUNCTIONGEMMA_SMOKE
    if (memcmp(bundle_base, "http://", 7) == 0) {
        unsigned requests = 0;
        rc = capyai_fg_store_stage_observed(fetch_http_fixture, &requests, buffer, capacity,
                                            progress, detail, ctx);
        kfree(buffer);
        return rc;
    }
#endif
    const struct tls_config tls = {
        .verify_peer = 1,
#ifdef CAPYOS_FUNCTIONGEMMA_PARALLEL_SMOKE
        .ca_cert = functiongemma_fixture_ca,
        .ca_cert_len = sizeof(functiongemma_fixture_ca),
#endif
    };
    const struct capyai_fg_https_source source = {
        .url = part_url, .embedded = embedded_part, .tls = &tls,
        .workers = CAPYOS_CAPYPKG_DOWNLOAD_WORKERS, .observer = observer,
    };
    rc = capyai_fg_store_stage_https(&source, buffer, capacity, progress, detail, ctx);
    kfree(buffer);
    return rc;
}

int capyai_fg_install_model(capyai_fg_progress_fn progress, void *ctx)
{
    return capyai_fg_install_model_observed(progress, NULL, ctx, NULL);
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
