#ifndef KERNEL_FUTEX_H
#define KERNEL_FUTEX_H

#include <stddef.h>
#include <stdint.h>

#define FUTEX_MAX_WAITERS 128u

#define FUTEX_OP_WAIT 0u
#define FUTEX_OP_WAKE 1u

/* Initialize/reset the global futex waiter table (P10, Etapa 16B). */
void futex_init(void);

/* Atomically compare *observed_val == expected and enqueue waiter (tid, key)
 * under the futex lock before sleeping (eliminates lost wakeups).
 * Returns slot >= 0 if queued, CAPY_ERR_AGAIN if *observed_val != expected,
 * or CAPY_ERR_NOMEM if waiter table is full. */
int futex_wait_prepare(uint64_t key, uint32_t observed_val, uint32_t expected,
                       uint32_t tid, uint64_t deadline_us);

/* Wake up to max_waiters queued on `key`. Writes woken TIDs into out_tids
 * (when non-NULL) up to out_cap. Returns total waiters woken. */
uint32_t futex_wake(uint64_t key, uint32_t max_waiters,
                    uint32_t *out_tids, size_t out_cap);

/* Check if waiter `slot` has been woken (1), timed out (CAPY_ERR_TIMEDOUT,
 * removing waiter), or is still queued (0). */
int futex_check_waiter(int slot, uint64_t now_us);

/* Remove a specific waiter TID (e.g. thread exit, cancel, force-kill). */
void futex_remove_waiter(uint32_t tid);

/* Remove all waiters whose key falls in [key_start, key_end) (e.g. unmap). */
uint32_t futex_cleanup_range(uint64_t key_start, uint64_t key_end);

/* Current queued waiter count (diagnostic / leak verification). */
uint32_t futex_waiter_count(void);

/* Registers SYS_FUTEX (58), SYS_THREAD_CREATE (59), SYS_THREAD_EXIT (60),
 * SYS_THREAD_JOIN (61), and SYS_SET_TLS (62). */
void syscall_futex_register(void);

/* P10b: validate ring-3 thread spawn arguments (canonical user, aligned stack,
 * non-null entry) before creating a task. */
int futex_validate_thread_args(uint64_t entry_rip, uint64_t user_rsp,
                               uint64_t tls_base);

#define FUTEX_MAX_THREADS_PER_PROC 32u
#define FUTEX_THREAD_RECORDS_MAX   128u

#define CAPY_THREAD_FLAG_DETACHED   0x01u
#define CAPY_THREAD_FLAG_VALID_MASK 0x01u

/* P10b: pure validator for optional guard page below a per-thread user stack.
 * When guard_va != 0, it must be canonical user, page-aligned, strictly below
 * [user_rsp - 16, user_rsp), and non-overlapping. */
int futex_validate_guard_page(uint64_t user_rsp, uint64_t guard_va);

/* P10b: detached exit-record table so SYS_THREAD_JOIN never dereferences a
 * recycled struct task slot even if scheduler_tick reaps a zombie thread. */
void futex_thread_rec_reset(void);
int futex_thread_rec_register(uint32_t tgid, uint32_t tid, uint8_t detached);
void futex_thread_rec_mark_exit(uint32_t tgid, uint32_t tid, int exit_code);
int futex_thread_rec_join_begin(uint32_t tgid, uint32_t tid,
                                int *out_exited, int *out_code);
void futex_thread_rec_join_finish(uint32_t tgid, uint32_t tid);
void futex_thread_rec_on_process_exit(uint32_t tgid);
uint32_t futex_thread_rec_count(void);

#ifdef CAPYOS_THREADS_SMOKE
void futex_threads_smoke_emit(const char *marker);
#endif

#endif /* KERNEL_FUTEX_H */
