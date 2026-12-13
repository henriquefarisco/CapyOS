#include "services/capyai_model_worker.h"

#include "auth/session.h"
#include "capy_functiongemma.h"
#include "drivers/timer/pit.h"
#include "kernel/container.h"
#include "kernel/elf_loader.h"
#include "kernel/pipe.h"
#include "kernel/process.h"
#include "kernel/scheduler.h"
#include "kernel/task.h"
#include "kernel/user_task_init.h"
#include "memory/kmem.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "services/capyai_model_store.h"

#include <string.h>

#ifdef CAPYOS_FUNCTIONGEMMA_SMOKE
#include "drivers/serial/serial_com1.h"
static void trace_worker(const char *point, uint32_t value)
{
    char number[11];
    size_t end = sizeof(number) - 1;
    number[end] = '\0';
    do {
        number[--end] = '0' + value % 10;
        value /= 10;
    } while (value);
    com1_puts("[capyai-model] worker ");
    com1_puts(point);
    com1_puts(" ");
    com1_puts(number + end);
    com1_puts("\r\n");
}
#else
#define trace_worker(point, value) ((void)0)
#endif

#define MODEL_TIMEOUT_TICKS 12000u
#define MODEL_WARMUP_TIMEOUT_TICKS 30000u
#define MODEL_MAX_WAIT_YIELDS 2000000u
#define MODEL_MAX_MESSAGES 256u
#define MODEL_ASSET_READ_BUDGET (256u * 1024u * 1024u)



struct broker {
    struct capyai_fg_store_reader store;
    uint8_t *transfer;
    uint32_t pid;
    uint32_t task_pid;
    int request_pipe;
    int result_pipe;
    uint64_t started;
    uint64_t timeout_ticks;
    unsigned waits;
    uint32_t serial;
    uint32_t generation;
};

_Static_assert(CAPYAI_FG_RANK_SIZE == CAPY_FG_MODEL_LABELS, "Worker rank size differs from selector");
static unsigned char broker_active;
static uint32_t window_generation;
static uint32_t next_generation;
static struct broker warm;
static struct capyai_fg_runtime_stats fg_stats;

static int cancelled(const struct broker *b)
{
    return b->generation && b->generation != __atomic_load_n(&window_generation, __ATOMIC_ACQUIRE);
}

/* The native scheduler uses one run queue and syscall entry already clears
 * IF. Use the same discipline for pipe and process operations here. */
static uint64_t irq_disable_save(void)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static void irq_restore(uint64_t flags)
{
    __asm__ volatile("pushq %0; popfq" :: "r"(flags) : "memory", "cc");
}

static int wait_for_worker(struct broker *broker)
{
    struct task *wt = broker->task_pid ? task_by_pid(broker->task_pid) : NULL;
    if (!wt || wt->state == TASK_STATE_ZOMBIE ||
        wt->state == TASK_STATE_DEAD || wt->state == TASK_STATE_UNUSED) {
        trace_worker("exited state", wt ? (uint32_t)wt->state : 99u);
        return -1;
    }
    const uint64_t limit = broker->timeout_ticks ? broker->timeout_ticks : MODEL_TIMEOUT_TICKS;
    if (cancelled(broker) || pit_ticks() - broker->started >= limit ||
        ++broker->waits >= MODEL_MAX_WAIT_YIELDS) {
        trace_worker("timeout ticks", (uint32_t)(pit_ticks() - broker->started));
        trace_worker("timeout waits", broker->waits);
        return -1;
    }
    if (wt->state == TASK_STATE_SLEEPING) {
        if (scheduler_can_sleep_current()) {
            task_sleep(1u);
        } else {
#if defined(__x86_64__) && !defined(UNIT_TEST)
            uint64_t rflags = 0;
            __asm__ volatile("pushfq; popq %0" : "=r"(rflags));
            const uint64_t tick = pit_ticks();
            while (pit_ticks() == tick && !cancelled(broker)) {
                __asm__ volatile("sti; hlt" ::: "memory");
            }
            if (!(rflags & 0x200u)) __asm__ volatile("cli" ::: "memory");
#else
            task_yield();
#endif
        }
        return 0;
    }
    struct task *cur = task_current();
    enum task_priority saved_pri = cur ? cur->priority : TASK_PRIORITY_NORMAL;
    int lowered = cur && cur->priority > wt->priority;
    if (lowered) cur->priority = wt->priority;
    task_yield();
    if (lowered) cur->priority = saved_pri;
    return 0;
}

static int send_bytes(struct broker *broker, const void *data, size_t bytes)
{
    const uint8_t *src = data;
    while (bytes) {
        const uint64_t flags = irq_disable_save();
        const int count = pipe_write(broker->request_pipe, src, bytes);
        const int open = pipe_read_end_open(broker->request_pipe);
        irq_restore(flags);
        if (count > 0) {
            src += (size_t)count;
            bytes -= (size_t)count;
        } else if (open != 1 || wait_for_worker(broker) != 0) {
            return -1;
        }
    }
    return 0;
}

static int receive_bytes(struct broker *broker, void *output, size_t bytes)
{
    uint8_t *dest = output;
    while (bytes) {
        const uint64_t flags = irq_disable_save();
        const int count = pipe_read(broker->result_pipe, dest, bytes);
        irq_restore(flags);
        if (count > 0) {
            dest += (size_t)count;
            bytes -= (size_t)count;
        } else if (count == 0 || wait_for_worker(broker) != 0) {
            return -1;
        }
    }
    return 0;
}

static int launch_worker(struct broker *broker, const uint8_t *elf, size_t elf_bytes)
{
    int request[2], result[2];
    const size_t cache_bytes = CAPY_FG_MODEL_BYTES - CAPY_FG_LAYER_DATA_OFFSET;
    struct pmm_stats memory;
    pmm_stats_get(&memory);
    /* Leave room for the worker ELF, kernel and existing desktop applications. */
    if (memory.free_bytes < cache_bytes + 128u * 1024u * 1024u) {
        trace_worker("low free mib", (uint32_t)(memory.free_bytes / (1024u * 1024u)));
        return -1;
    }
    const uint64_t flags = irq_disable_save();
    struct process *p = process_create_root("capyai-model", UINT32_MAX, UINT32_MAX);
    if (!p) {
        trace_worker("create failed", 0);
        goto fail;
    }
    const int loaded = elf_load_into_process(p, elf, elf_bytes);
    if (loaded != 0 || !p->main_thread || !p->main_thread->kernel_stack) {
        trace_worker("load failed", (uint32_t)(-loaded));
        goto fail_process;
    }
    if (vmm_register_anon_region(p->address_space, CAPYAI_FG_CACHE_VADDR,
            (cache_bytes + VMM_PAGE_SIZE - 1u) / VMM_PAGE_SIZE,
            VMM_PAGE_USER | VMM_PAGE_WRITE | VMM_PAGE_NX) != 0) {
        trace_worker("anon region failed", 0);
        goto fail_process;
    }
    if (pipe_create(request) != 0) {
        trace_worker("request pipe failed", 0);
        goto fail_process;
    }
    if (pipe_create(result) != 0) {
        pipe_close_read(request[0]);
        pipe_close_write(request[0]);
        trace_worker("result pipe failed", 0);
        goto fail_process;
    }
    p->fds[0] = (struct file_descriptor){
        .type = FD_TYPE_PIPE, .flags = FD_PIPE_FLAG_READ,
        .private_data = (void *)(intptr_t)request[0],
    };
    p->fds[1] = (struct file_descriptor){
        .type = FD_TYPE_PIPE, .flags = FD_PIPE_FLAG_WRITE,
        .private_data = (void *)(intptr_t)result[0],
    };
    p->pipe_only = 1;
    p->state = PROC_STATE_RUNNING;
    {
      struct capy_container_limits limits;
      container_default_limits(CAPY_TIER_BACKGROUND_WORKER, &limits);
      limits.max_ram_pages = (cache_bytes + 16u * 1024u * 1024u) / 4096u;
      limits.cpu_quota_ticks = 6u;
      limits.cpu_window_ticks = 10u;
      (void)container_create_for_process(p, CAPY_TIER_BACKGROUND_WORKER, &limits);
    }
    p->main_thread->priority = TASK_PRIORITY_LOW;
    task_set_cpu_quota(p->main_thread, 6u, 10u);
    broker->pid = p->pid;
    broker->task_pid = p->main_thread->pid;
    broker->request_pipe = request[0];
    broker->result_pipe = result[0];
    user_task_arm_for_first_dispatch(p->main_thread, p->main_thread->context.rip,
                                    p->main_thread->context.rsp);
    scheduler_add(p->main_thread);
    irq_restore(flags);
    trace_worker("launched pid", p->pid);
    return 0;

fail_process:
    process_destroy(p);
fail:
    irq_restore(flags);
    return -1;
}

static void close_worker(struct broker *broker)
{
    const uint64_t flags = irq_disable_save();
    pipe_close_write(broker->request_pipe);
    pipe_close_read(broker->result_pipe);
    (void)process_kill(broker->pid, 15);
    irq_restore(flags);
}

static void discard_worker(void)
{
    if (!warm.pid) return;
    close_worker(&warm);
    kfree(warm.store.buffer);
    memset(&warm, 0, sizeof(warm));
}

void capyai_fg_window_opened(void)
{
    struct pmm_stats mem;
    pmm_stats_get(&mem);
    if (!++next_generation) ++next_generation;
    __atomic_store_n(&fg_stats.pre_open_free_bytes, mem.free_bytes, __ATOMIC_RELEASE);
    __atomic_store_n(&fg_stats.worker_running, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&fg_stats.warm_loaded, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&window_generation, next_generation, __ATOMIC_RELEASE);
}

void capyai_fg_window_closed(void)
{
    struct pmm_stats mem;
    __atomic_store_n(&window_generation, 0, __ATOMIC_RELEASE);
    if (!__atomic_test_and_set(&broker_active, __ATOMIC_ACQUIRE)) {
        discard_worker();
        pmm_stats_get(&mem);
        fg_stats.post_close_free_bytes = mem.free_bytes;
        fg_stats.worker_running = 0u;
        fg_stats.warm_loaded = 0u;
        __atomic_clear(&broker_active, __ATOMIC_RELEASE);
    }
}

void capyai_fg_stats_get(struct capyai_fg_runtime_stats *out)
{
    if (!out) return;
    *out = fg_stats;
}

int capyai_fg_available(void)
{
    struct session_context *previous = session_active();
    session_set_active(NULL);
    const int ready = capyai_fg_store_ready();
    session_set_active(previous);
    return ready;
}

static int serve_asset(struct broker *broker, const struct capyai_fg_wire_frame *event)
{
    static const uint32_t limits[] = {
        [CAPYAI_FG_WEIGHTS] = CAPY_FG_MODEL_BYTES,
        [CAPYAI_FG_TOKENIZER] = CAPY_FG_TOKENIZER_BYTES,
        [CAPYAI_FG_SELECTOR] = CAPY_FG_SELECTOR_BYTES,
    };
    if (event->component >= sizeof(limits) / sizeof(limits[0]) ||
        !event->bytes || event->offset >= limits[event->component] ||
        event->bytes > limits[event->component] - event->offset)
        return -1;
    const uint32_t status = 0;
    if (send_bytes(broker, &status, sizeof(status)) != 0)
        return -1;
    uint32_t offset = event->offset;
    uint32_t remaining = event->bytes;
    while (remaining) {
        const size_t count = remaining > PIPE_BUF_SIZE ? PIPE_BUF_SIZE : remaining;
        /* Only the fixed, authenticated store is accessed in system scope. */
        struct session_context *previous = session_active();
        session_set_active(NULL);
        const int rc = capyai_fg_store_read(&broker->store, (enum capyai_fg_component)event->component,
                                            offset, broker->transfer, count);
        session_set_active(previous);
        if (rc != 0) {
            trace_worker("authenticated asset read failed at offset", offset);
            return -1;
        }
        if (send_bytes(broker, broker->transfer, count) != 0) return -1;
        remaining -= (uint32_t)count;
        offset += (uint32_t)count;
    }
    return 0;
}

static int worker_exchange(struct broker *broker, const char *text, size_t bytes,
                           const int16_t *bins, uint32_t flags, uint8_t *rank)
{
    const struct capyai_fg_wire_frame request = {
        CAPYAI_FG_WIRE_VERSION, CAPYAI_FG_WIRE_REQUEST, ++broker->serial, 0, 0, (uint32_t)bytes, flags,
    };
    if (send_bytes(broker, &request, sizeof(request)) != 0 ||
        send_bytes(broker, bins, CAPYAI_FG_LEXICAL_BINS * sizeof(*bins)) != 0 ||
        send_bytes(broker, text, bytes) != 0)
        return -1;
    size_t budget = MODEL_ASSET_READ_BUDGET;
    for (unsigned i = 0; i < MODEL_MAX_MESSAGES; ++i) {
        struct capyai_fg_wire_frame event;
        if (receive_bytes(broker, &event, sizeof(event)) != 0) {
            trace_worker("closed or stalled before frame", i);
            return -1;
        }
        if (event.version != CAPYAI_FG_WIRE_VERSION || event.request_id != request.request_id || event.flags) {
            trace_worker("invalid frame", i);
            return -1;
        }
        if (i < 4 || i % 4 == 0) trace_worker("asset exchange frame", i);
        if (event.kind == CAPYAI_FG_WIRE_RANKING) {
            uint8_t proposal[CAPYAI_FG_RANK_SIZE];
            if (event.component || event.offset || event.bytes != sizeof(proposal) ||
                receive_bytes(broker, proposal, sizeof(proposal)) != 0)
                return -1;
            uint32_t seen = 0;
            for (size_t label = 0; label < sizeof(proposal); ++label) {
                if (proposal[label] >= sizeof(proposal) || (seen & (1u << proposal[label])))
                    return -1;
                seen |= 1u << proposal[label];
            }
            memcpy(rank, proposal, sizeof(proposal));
            return 0;
        }
        if (event.kind != CAPYAI_FG_WIRE_ASSET_READ || event.bytes > budget) {
            trace_worker("unexpected kind or asset budget exceeded", event.kind);
            return -1;
        }
        if (serve_asset(broker, &event) != 0) return -1;
        budget -= event.bytes;
    }
    return -1;
}

static int worker_warmup_exchange(struct broker *broker)
{
    const struct capyai_fg_wire_frame request = {
        CAPYAI_FG_WIRE_VERSION, CAPYAI_FG_WIRE_WARMUP, ++broker->serial, 0, 0, 0, 0,
    };
    if (send_bytes(broker, &request, sizeof(request)) != 0)
        return -1;
    size_t budget = MODEL_ASSET_READ_BUDGET;
    for (unsigned i = 0; i < MODEL_MAX_MESSAGES; ++i) {
        struct capyai_fg_wire_frame event;
        if (receive_bytes(broker, &event, sizeof(event)) != 0)
            return -1;
        if (event.version != CAPYAI_FG_WIRE_VERSION ||
            event.request_id != request.request_id || event.flags)
            return -1;
        trace_worker("warmup frame", i);
        if (event.kind == CAPYAI_FG_WIRE_WARMUP_OK) {
            if (event.component || event.offset || event.bytes) return -1;
            return 0;
        }
        if (event.kind != CAPYAI_FG_WIRE_ASSET_READ || event.bytes > budget)
            return -1;
        if (serve_asset(broker, &event) != 0) return -1;
        budget -= event.bytes;
    }
    return -1;
}

static void ensure_worker_launched(uint32_t generation)
{
    if (warm.pid) return;
    const size_t capacity = capyai_fg_store_buffer_bytes();
    uint8_t *buffer = kalloc(capacity + PIPE_BUF_SIZE);
    if (!buffer) {
        trace_worker("kalloc failed", 0);
        return;
    }
    struct session_context *previous = session_active();
    session_set_active(NULL);
    const int open = capyai_fg_store_open(&warm.store, buffer, capacity);
    size_t elf_bytes = 0;
    const int runtime = open ? -1 : capyai_fg_read_worker(buffer, capacity, &elf_bytes);
    session_set_active(previous);
    if (open) trace_worker("store open failed", 0);
    else if (runtime) trace_worker("read worker failed", 0);
    if (runtime == 0 && launch_worker(&warm, buffer, elf_bytes) == 0) {
        warm.transfer = buffer + capacity;
        warm.generation = generation;
        fg_stats.worker_running = 1u;
    } else {
        kfree(buffer);
        memset(&warm, 0, sizeof(warm));
    }
}

int capyai_fg_warmup(void)
{
    uint32_t generation;
    int rc = -1;
    if (!task_current()) return -1;
    if (__atomic_test_and_set(&broker_active, __ATOMIC_ACQUIRE)) return -1;
    generation = __atomic_load_n(&window_generation, __ATOMIC_ACQUIRE);
    if (!generation) {
        __atomic_clear(&broker_active, __ATOMIC_RELEASE);
        return 0;
    }
    if (warm.pid && warm.generation != generation) discard_worker();
    ensure_worker_launched(generation);
    if (warm.pid && !cancelled(&warm)) {
        const uint64_t t0 = pit_ticks();
        warm.started = t0;
        warm.timeout_ticks = MODEL_WARMUP_TIMEOUT_TICKS;
        warm.waits = 0;
        rc = worker_warmup_exchange(&warm);
        if (rc == 0) {
            struct pmm_stats mem;
            pmm_stats_get(&mem);
            fg_stats.warmup_ticks = pit_ticks() - t0;
            fg_stats.warm_free_bytes = mem.free_bytes;
            fg_stats.warm_loaded = 1u;
        }
    }
    uint64_t irq = irq_disable_save();
    if (rc || !generation || cancelled(&warm)) {
        discard_worker();
        fg_stats.worker_running = 0u;
        fg_stats.warm_loaded = 0u;
    }
    __atomic_clear(&broker_active, __ATOMIC_RELEASE);
    irq_restore(irq);
    return rc;
}

int capyai_fg_infer(const char *text, size_t bytes, const int16_t *bins,
                    uint32_t flags, uint8_t rank[CAPYAI_FG_RANK_SIZE])
{
    if (!task_current() || !text || !bytes || bytes > CAPY_FG_TEXT_MAX ||
        !bins || !rank || flags >> CAPYAI_FG_LEXICAL_FLAGS)
        return -1;
    if (__atomic_test_and_set(&broker_active, __ATOMIC_ACQUIRE))
        return -1;
    const uint32_t generation = __atomic_load_n(&window_generation, __ATOMIC_ACQUIRE);
    if (warm.pid && warm.generation != generation) discard_worker();
    int rc = -1;
    ensure_worker_launched(generation);
    if (warm.pid && !cancelled(&warm)) {
        const uint64_t t0 = pit_ticks();
        warm.started = t0;
        warm.timeout_ticks = fg_stats.warm_loaded ? MODEL_TIMEOUT_TICKS
                                                  : MODEL_WARMUP_TIMEOUT_TICKS;
        warm.waits = 0;
        rc = worker_exchange(&warm, text, bytes, bins, flags, rank);
        if (rc == 0) {
            fg_stats.last_infer_ticks = pit_ticks() - t0;
            fg_stats.infer_count++;
            if (!fg_stats.warm_loaded) {
                struct pmm_stats mem;
                pmm_stats_get(&mem);
                fg_stats.warm_free_bytes = mem.free_bytes;
                fg_stats.warm_loaded = 1u;
            }
        }
    }
    uint64_t irq = irq_disable_save();
    if (rc || !generation || cancelled(&warm)) {
        discard_worker();
        fg_stats.worker_running = 0u;
        fg_stats.warm_loaded = 0u;
    }
    __atomic_clear(&broker_active, __ATOMIC_RELEASE);
    irq_restore(irq);
    return rc;
}
