/* Initial installation and an updated kernel use the same pinned bundle. */
#include "services/capyai_model_store.h"

#include "arch/x86_64/storage_runtime.h"
#include "auth/session.h"
#include "boot/boot_slot.h"
#include "drivers/timer/pit.h"
#include "fs/vfs.h"
#include "kernel/log/klog.h"
#include "kernel/task.h"
#include "kernel/worker.h"
#include "memory/kmem.h"
#include "net/http.h"
#include "net/stack.h"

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

#define RETRY_TICKS (60u * 100u)
#define HEALTH_CHECK_TICKS 100u

static const char bundle_base[] = CAPYAI_FG_BUNDLE_BASE;
static int pool = -1;
static unsigned char pending;
static unsigned char finished;
static uint64_t next_check;

static int fetch_part(void *ctx, const char *asset, void *out,
                      size_t capacity, size_t *bytes)
{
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
#ifdef CAPYOS_FUNCTIONGEMMA_SMOKE
    unsigned *requests = ctx;
    const uint64_t start = pit_ticks();
    const int rc = base_size >= 7 && memcmp(bundle_base, "http://", 7) == 0
                 ? http_download(url, out, capacity, bytes)
                 : http_download_https(url, out, capacity, bytes);
#else
    (void)ctx;
    const int rc = http_download_https(url, out, capacity, bytes);
#endif
#ifdef CAPYOS_FUNCTIONGEMMA_SMOKE
    if (++*requests <= 2)
        trace_time(asset, (uint32_t)(pit_ticks() - start));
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

static int confirmed_boot(void)
{
    struct boot_slot_attempt_handoff attempt;
    struct boot_slot_snapshot snapshot;
    if (x64_storage_runtime_current_boot_attempt(&attempt) != 0 ||
        !(attempt.flags & BOOT_HANDOFF_SLOT_ATTEMPT_VALID) ||
        (attempt.flags & BOOT_HANDOFF_SLOT_ATTEMPT_ROLLBACK) ||
        attempt.slot >= BOOT_SLOT_COUNT || boot_slot_snapshot_get(&snapshot) != 0)
        return 0;
    const struct boot_slot_manager *manager = &snapshot.manager;
    return !manager->rollback_pending && snapshot.generation >= attempt.generation &&
           manager->active_slot == attempt.slot && manager->confirmed_slot == attempt.slot &&
           manager->slots[attempt.slot].health_confirmed;
}

static void deliver(void *ctx)
{
    (void)ctx;
    const size_t capacity = capyai_fg_store_buffer_bytes();
    void *buffer = kalloc(capacity);
    unsigned requests = 0;
    const int rc = buffer ? capyai_fg_store_stage(fetch_part, &requests, buffer, capacity)
                          : CAPYAI_FG_STAGE_STORAGE;
    if (buffer)
        kfree(buffer);
    if (rc == CAPYAI_FG_STAGE_OK) {
        klog(KLOG_INFO, "[capyai-model] Verified FunctionGemma bundle is active.");
#ifdef CAPYOS_FUNCTIONGEMMA_SMOKE
        com1_puts("[capyai-model] Verified FunctionGemma bundle is active.\r\n");
#endif
        __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
    } else {
        klog_dec(KLOG_WARN, "[capyai-model] Staging incomplete, code ", (uint32_t)(-rc));
#ifdef CAPYOS_FUNCTIONGEMMA_SMOKE
        com1_puts("[capyai-model] Staging incomplete\r\n");
#endif
        __atomic_store_n(&next_check, pit_ticks() + RETRY_TICKS, __ATOMIC_RELEASE);
    }
    __atomic_clear(&pending, __ATOMIC_RELEASE);
}

void capyai_fg_delivery_poll(void)
{
    if (!valid_origin() || !task_current() || __atomic_load_n(&finished, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&next_check, __ATOMIC_ACQUIRE) > pit_ticks() ||
        __atomic_test_and_set(&pending, __ATOMIC_ACQUIRE))
        return;

    struct vfs_stat setup;
    struct session_context *previous = session_active();
    session_set_active(NULL);
    const int installed = vfs_stat_path("/system/first-run.done", &setup) == 0 &&
                          setup.mode == VFS_MODE_FILE && setup.uid == 0;
    const int ready = installed && capyai_fg_store_ready();
    session_set_active(previous);
    if (ready) {
        __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
    } else if (installed && confirmed_boot()) {
        struct net_stack_status status;
        if (net_stack_status(&status) == 0 && status.ready && status.ipv4.addr) {
            if (pool < 0) pool = worker_pool_create("capyai-delivery", 1);
            if (pool >= 0 && worker_pool_submit((uint32_t)pool, deliver, NULL) == 0)
                return;
        }
    }
    __atomic_store_n(&next_check, pit_ticks() + HEALTH_CHECK_TICKS, __ATOMIC_RELEASE);
    __atomic_clear(&pending, __ATOMIC_RELEASE);
}
