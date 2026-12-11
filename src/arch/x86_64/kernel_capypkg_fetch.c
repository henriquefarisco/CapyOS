#include "arch/x86_64/kernel_main_internal.h"
#include "auth/session.h"
#include "fs/vfs.h"
#include "security/tls.h"
#include "services/capypkg_fetch_pool.h"
#include "services/capypkg_local_bundle.h"
#include "services/capypkg_runtime.h"

#include <string.h>

#ifdef CAPYOS_PARALLEL_INSTALL_SMOKE
#include "parallel_install_fixture.h"
#endif

#ifndef CAPYOS_CAPYPKG_DOWNLOAD_WORKERS
#define CAPYOS_CAPYPKG_DOWNLOAD_WORKERS CAPYPKG_FETCH_WORKERS_DEFAULT
#endif

struct package_staging {
    struct capypkg_prefetch *item;
    struct file *file;
    char path[CAPYPKG_PATH_MAX];
};

static int package_stage_reset(void *context) {
    struct package_staging *stage = context;
    struct session_context *previous = session_active();
    session_set_active(NULL);
    if (stage->file) {
        vfs_close(stage->file);
        stage->file = NULL;
    }
    int rc = vfs_unlink(stage->path);
    if ((rc == 0 || vfs_last_error() == VFS_ERR_NOT_FOUND) &&
        vfs_create(stage->path, VFS_MODE_FILE, NULL) == 0) {
        stage->file = vfs_open(stage->path, VFS_OPEN_WRITE);
    }
    session_set_active(previous);
    return stage->file ? 0 : -1;
}

static int package_stage_write(void *context, const uint8_t *data, size_t length) {
    struct package_staging *stage = context;
    struct session_context *previous = session_active();
    session_set_active(NULL);
    long wrote = vfs_write(stage->file, data, length);
    session_set_active(previous);
    return wrote == (long)length ? 0 : -1;
}

static int package_stage_finish(void *context, int keep) {
    struct package_staging *stage = context;
    struct session_context *previous = session_active();
    session_set_active(NULL);
    int rc = 0;
    if (stage->file) {
        if (keep) rc = vfs_fsync(stage->file);
        if (vfs_close(stage->file) != 0) rc = -1;
        stage->file = NULL;
    } else if (keep) {
        rc = -1;
    }
    if (rc || !keep) (void)vfs_unlink(stage->path);
    session_set_active(previous);
    return rc;
}

static void package_stage_progress(void *context, enum capypkg_fetch_state state, size_t bytes, size_t total) {
    struct package_staging *stage = context;
    capypkg_prefetch_progress(stage->item->entry.name, state, bytes, total);
}

void kernel_capypkg_prefetch(struct capypkg_prefetch *items, size_t count,
                             const struct capypkg_fetch_observer *observer) {
    static const struct capypkg_fetch_ops ops = {
        package_stage_reset, package_stage_write, package_stage_finish, package_stage_progress
    };
    struct capypkg_fetch_job jobs[CAPYPKG_FETCH_WORKERS_MAX];
    struct package_staging stages[CAPYPKG_FETCH_WORKERS_MAX];
    struct tls_config tls = { .verify_peer = 1 };
#ifdef CAPYOS_PARALLEL_INSTALL_SMOKE
    tls.ca_cert = parallel_install_ca;
    tls.ca_cert_len = sizeof(parallel_install_ca);
#endif
    size_t pending = 0;
    for (size_t i = 0; i < count && pending < CAPYPKG_FETCH_WORKERS_MAX; ++i) {
        struct capypkg_entry *entry = &items[i].entry;
        struct capypkg_entry installed;
        if (memcmp(entry->payload_url, "https://", 8u) != 0 ||
            capypkg_local_bundle_contains(entry->payload_url) ||
            (capypkg_installed_get(entry->name, &installed) == CAPYPKG_OK &&
             memcmp(installed.version, entry->version, strlen(entry->version) + 1u) == 0)) continue;

        items[i].attempted = 1;
        items[i].result = CAPYPKG_ERR_INVALID_ARG;
        if (capypkg_prefetch_path(entry, stages[pending].path) != 0) continue;
        stages[pending].file = NULL;
        stages[pending].item = &items[i];
        jobs[pending] = (struct capypkg_fetch_job) {
            .url = entry->payload_url,
            .sha256 = entry->payload_sha256,
            .expected_bytes = entry->size_bytes,
            .context = &stages[pending],
        };
        ++pending;
    }
    if (!pending) return;

    struct session_context *previous = session_active();
    session_set_active(NULL);
    int rc = kernel_ensure_directory_recursive(CAPYPKG_DIR_UPDATES);
    session_set_active(previous);
    if (rc != 0) {
        for (size_t i = 0; i < pending; ++i) stages[i].item->result = CAPYPKG_ERR_STORAGE;
        return;
    }

    capypkg_fetch_pool_run(jobs, pending, CAPYOS_CAPYPKG_DOWNLOAD_WORKERS, &tls, &ops, observer);
    for (size_t i = 0; i < pending; ++i) {
        stages[i].item->result = jobs[i].result;
        stages[i].item->bytes = jobs[i].received;
    }
}
