#include "services/capyai_model_worker.h"

#include "auth/session.h"
#include "capy_functiongemma.h"
#include "drivers/timer/pit.h"
#include "kernel/elf_loader.h"
#include "kernel/pipe.h"
#include "kernel/process.h"
#include "kernel/scheduler.h"
#include "kernel/task.h"
#include "kernel/user_task_init.h"
#include "memory/kmem.h"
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
#define MODEL_MAX_WAIT_YIELDS 500000u
#define MODEL_MAX_MESSAGES 256u
#define MODEL_ASSET_READ_BUDGET (256u * 1024u * 1024u)

extern const uint8_t _binary_capyai_model_elf_start[];
extern const uint8_t _binary_capyai_model_elf_end[];

struct broker {
    struct capyai_fg_store_reader store;
    uint8_t *transfer;
    uint32_t pid;
    int request_pipe;
    int result_pipe;
    uint64_t started;
    unsigned waits;
};

_Static_assert(CAPYAI_FG_RANK_SIZE == CAPY_FG_MODEL_LABELS, "Worker rank size differs from selector");
static unsigned char broker_active;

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
    if (pit_ticks() - broker->started >= MODEL_TIMEOUT_TICKS ||
        ++broker->waits >= MODEL_MAX_WAIT_YIELDS) {
        trace_worker("timeout ticks", (uint32_t)(pit_ticks() - broker->started));
        trace_worker("timeout waits", broker->waits);
        return -1;
    }
    task_yield();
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

static int launch_worker(struct broker *broker)
{
    int request[2], result[2];
    const uint64_t flags = irq_disable_save();
    struct process *p = process_create_root("capyai-model", UINT32_MAX, UINT32_MAX);
    if (!p) {
        trace_worker("create failed", 0);
        goto fail;
    }
    const size_t elf_bytes = (uintptr_t)_binary_capyai_model_elf_end -
                             (uintptr_t)_binary_capyai_model_elf_start;
    const int loaded = elf_load_into_process(p, _binary_capyai_model_elf_start, elf_bytes);
    if (loaded != 0 || !p->main_thread || !p->main_thread->kernel_stack) {
        trace_worker("load failed", (uint32_t)(-loaded));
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
    broker->pid = p->pid;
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
        CAPYAI_FG_WIRE_VERSION, CAPYAI_FG_WIRE_REQUEST, 1, 0, 0, (uint32_t)bytes, flags,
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

int capyai_fg_infer(const char *text, size_t bytes, const int16_t *bins,
                    uint32_t flags, uint8_t rank[CAPYAI_FG_RANK_SIZE])
{
    if (!task_current() || !text || !bytes || bytes > CAPY_FG_TEXT_MAX ||
        !bins || !rank || flags >> CAPYAI_FG_LEXICAL_FLAGS)
        return -1;
    if (__atomic_test_and_set(&broker_active, __ATOMIC_ACQUIRE))
        return -1;
    const size_t capacity = capyai_fg_store_buffer_bytes();
    uint8_t *buffer = kalloc(capacity + PIPE_BUF_SIZE);
    int rc = -1;
    if (buffer) {
        struct broker broker = {.transfer = buffer + capacity, .started = pit_ticks()};
        struct session_context *previous = session_active();
        session_set_active(NULL);
        const int open = capyai_fg_store_open(&broker.store, buffer, capacity);
        session_set_active(previous);
        if (open != 0) trace_worker("store unavailable", 0);
        if (open == 0 && launch_worker(&broker) == 0) {
            rc = worker_exchange(&broker, text, bytes, bins, flags, rank);
            close_worker(&broker);
        }
        kfree(buffer);
    } else {
        trace_worker("allocation failed", 0);
    }
    __atomic_clear(&broker_active, __ATOMIC_RELEASE);
    return rc;
}
