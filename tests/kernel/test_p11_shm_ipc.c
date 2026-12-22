/* T11 (P11, Etapa 16B) — Shared-memory ownership, non-exec permissions,
 * generation-checked handles, single-charge PMM accounting, bounded ring IPC
 * with 1,000 sequenced checksummed buffers, backpressure, slow consumer,
 * unauthorized peer, concurrent unmap, cancel, and peer-death cleanup. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "kernel/container.h"
#include "kernel/process.h"
#include "kernel/scheduler.h"
#include "kernel/shm_ipc.h"
#include "kernel/syscall_native_abi.h"
#include "kernel/task.h"
#include "memory/pmm.h"
#include "memory/vmm.h"

extern void stub_vmm_set_active_address_space(const struct vmm_address_space *as);
extern void process_set_current(struct process *p);

void arch_sched_apply_kernel_stack(struct task *next) { (void)next; }
void x64_task_save_fpu(struct task *t) { (void)t; }
void x64_task_restore_fpu(struct task *t) { (void)t; }
int scheduler_fairness_smoke_try_latch_global(int src, int dst) {
  (void)src; (void)dst; return 0;
}
void scheduler_fairness_smoke_emit_marker(void) {}
void context_switch(struct task_context *old_ctx, struct task_context *new_ctx) {
  (void)old_ctx; (void)new_ctx;
}
int elf_validate(const uint8_t *data, size_t size) {
  (void)data; (void)size; return -1;
}
int elf_load_into_process(struct process *proc, const uint8_t *data, size_t size) {
  (void)proc; (void)data; (void)size; return -1;
}

static uint32_t fnv32(uint64_t seq, uint64_t off, uint64_t len) {
  uint32_t h = 2166136261u;
  uint64_t vals[3] = { seq, off, len };
  for (int i = 0; i < 3; ++i) {
    uint64_t v = vals[i];
    for (int b = 0; b < 8; ++b) {
      h ^= (uint32_t)(v & 0xFFu);
      h *= 16777619u;
      v >>= 8;
    }
  }
  return h;
}

int main(void) {
  int f = 0;
  struct pmm_region reg = { .base = 0x00400000ULL, .length = 64ULL * 1024ULL * 1024ULL, .type = 1u };
  struct pmm_stats p0, p1;
  struct shm_ipc_stats st;
  struct capy_gen_handle shm_h, stale_h, ch_h;
  uint64_t va_a = 0u, va_b = 0u, phys0 = 0u, phys1 = 0u;
  uint64_t sz = 0u;
  uint32_t refs = 0u;

  stub_vmm_set_active_address_space(NULL);
  process_set_current(NULL);
  pmm_init(&reg, 1u);
  pmm_frame_refcount_init();
  task_system_init();
  scheduler_init(SCHED_POLICY_PRIORITY);
  process_system_init();
  container_init();
  shm_ipc_init();
  pmm_stats_get(&p0);

  /* 1. Invalid sizes, EXEC/unknown permission flags must fail closed. */
  if (shm_create(10u, 0u, 0u, SHM_PERM_READ, &shm_h) != CAPY_ERR_BADSIZE) f++;
  if (shm_create(10u, 0u, 1234u, SHM_PERM_READ, &shm_h) != CAPY_ERR_BADSIZE) f++;
  if (shm_create(10u, 0u, SHM_MAX_SIZE_BYTES + 4096ULL, SHM_PERM_READ, &shm_h) != CAPY_ERR_BADSIZE) f++;
  if (shm_create(10u, 0u, 4096u, SHM_PERM_READ | 0x10u, &shm_h) != CAPY_ERR_FLAGS) f++;

  /* 2. Single-charge PMM accounting & explicit grant / zero-copy frame sharing. */
  if (shm_create(10u, 0u, 16384u, SHM_PERM_READ | SHM_PERM_WRITE | SHM_PERM_MAP | SHM_PERM_TRANSFER, &shm_h) != 0) f++;
  pmm_stats_get(&p1);
  if (p0.used_pages + 4u != p1.used_pages) f++;
  /* Unauthorized peer (PID 20) cannot map or query frames before grant. */
  if (shm_map(20u, shm_h, SHM_PERM_READ | SHM_PERM_MAP, &va_b) != CAPY_ERR_ACCESS) f++;
  if (shm_map(99u, shm_h, SHM_PERM_READ | SHM_PERM_MAP, &va_b) != CAPY_ERR_ACCESS) f++;
  /* Owner maps RW; peer gets RO grant only and cannot escalate to RW. */
  if (shm_map(10u, shm_h, SHM_PERM_READ | SHM_PERM_WRITE | SHM_PERM_MAP, &va_a) != 0) f++;
  if (shm_grant(10u, shm_h, 20u, SHM_PERM_READ | SHM_PERM_MAP) != 0) f++;
  if (shm_map(20u, shm_h, SHM_PERM_READ | SHM_PERM_WRITE | SHM_PERM_MAP, &va_b) != CAPY_ERR_ACCESS) f++;
  if (shm_map(20u, shm_h, SHM_PERM_READ | SHM_PERM_MAP, &va_b) != 0) f++;
  /* Both peers observe identical physical frame (zero copy). */
  if (shm_get_frame(10u, shm_h, 0u, &phys0) != 0) f++;
  if (shm_get_frame(20u, shm_h, 0u, &phys1) != 0 || phys0 != phys1) f++;
  if (shm_query_size(shm_h, &sz, &refs) != 0 || sz != 16384u || refs != 3u) f++;
  /* Physical pages charged ONCE even with two mappings. */
  pmm_stats_get(&p1);
  if (p0.used_pages + 4u != p1.used_pages) f++;

  /* 3. Bounded ring IPC: 1,000 sequenced, checksummed buffers with explicit acks
   *    and slow-consumer backpressure check. */
  if (ipc_channel_create(10u, 20u, &ch_h) != 0) f++;
  for (uint32_t i = 0u; i < 1000u; ++i) {
    struct capy_ipc_msg_hdr tx, rx;
    uint64_t seq = 0u;
    uint64_t off = (uint64_t)(i % 4u) * 4096u;
    uint64_t len = 4096u;
    tx.abi_version = CAPY_IPC_ABI_VERSION;
    tx.struct_size = (uint32_t)sizeof(tx);
    tx.msg_type = 1u;
    tx.flags = CAPY_IPC_FLAG_ACK;
    tx.seq = 0u;
    tx.shm_id = shm_h.id;
    tx.shm_gen = shm_h.generation;
    tx.offset = off;
    tx.length = len;
    tx.checksum = fnv32(i + 1u, off, len);
    tx.reserved = 0u;
    if (ipc_send(10u, ch_h, &tx, &seq) != 0 || seq != (uint64_t)(i + 1u)) f++;
    if (ipc_send(99u, ch_h, &tx, &seq) != CAPY_ERR_ACCESS) f++;
    if (ipc_recv(20u, ch_h, &rx) != 0) f++;
    if (rx.seq != seq || rx.offset != off || rx.length != len) f++;
    if (rx.checksum != fnv32(rx.seq, rx.offset, rx.length)) f++;
    if (ipc_ack_buffer(20u, ch_h, rx.seq) != 0) f++;
  }

  /* Slow consumer: filling IPC_RING_CAP without ack triggers CAPY_ERR_AGAIN. */
  for (uint32_t i = 0u; i < IPC_RING_CAP; ++i) {
    struct capy_ipc_msg_hdr tx = {
      .abi_version = CAPY_IPC_ABI_VERSION,
      .struct_size = (uint32_t)sizeof(tx),
      .msg_type = 2u,
      .flags = CAPY_IPC_FLAG_ACK,
      .shm_id = shm_h.id,
      .shm_gen = shm_h.generation,
      .offset = 0u,
      .length = 64u,
    };
    if (ipc_send(10u, ch_h, &tx, NULL) != 0) f++;
  }
  {
    struct capy_ipc_msg_hdr tx = {
      .abi_version = CAPY_IPC_ABI_VERSION,
      .struct_size = (uint32_t)sizeof(tx),
      .msg_type = 2u,
      .flags = CAPY_IPC_FLAG_ACK,
      .shm_id = shm_h.id,
      .shm_gen = shm_h.generation,
      .offset = 0u,
      .length = 64u,
    };
    struct capy_ipc_msg_hdr bad = tx;
    bad.offset = 16384u; /* overflow check */
    bad.length = 1u;
    if (ipc_send(10u, ch_h, &tx, NULL) != CAPY_ERR_AGAIN) f++;
    if (ipc_send(10u, ch_h, &bad, NULL) != CAPY_ERR_BADSIZE) f++;
  }

  /* 4. Unmap by owner, revoke while peer still mapped -> stays alive until peer
   *    exits/unmaps, then reclaims all frames cleanly! */
  if (shm_unmap(10u, shm_h, va_a) != 0) f++;
  if (shm_revoke(10u, shm_h) != 0) f++;
  if (shm_map(20u, shm_h, SHM_PERM_READ | SHM_PERM_MAP, &va_a) != CAPY_ERR_STALE) f++;
  /* Peer 20 dies: mapping & IPC channel cleaned automatically. */
  shm_ipc_on_process_exit(20u);
  {
    struct capy_ipc_msg_hdr rx;
    if (ipc_recv(10u, ch_h, &rx) != CAPY_ERR_STALE) f++;
  }
  if (ipc_channel_close(10u, ch_h) != 0) f++;
  stale_h = shm_h;
  if (shm_query_size(stale_h, &sz, &refs) != CAPY_ERR_STALE) f++;

  /* 5. Stale generation check on slot reuse. */
  if (shm_create(30u, 0u, 4096u, SHM_PERM_READ | SHM_PERM_MAP, &shm_h) != 0) f++;
  if (shm_h.id == stale_h.id && shm_h.generation == stale_h.generation) f++;
  if (shm_query_size(stale_h, &sz, &refs) != CAPY_ERR_STALE) f++;
  /* Cancel path check. */
  if (ipc_channel_create(30u, 40u, &ch_h) != 0) f++;
  if (ipc_channel_cancel(30u, ch_h) != 0) f++;
  {
    struct capy_ipc_msg_hdr tx = {
      .abi_version = CAPY_IPC_ABI_VERSION,
      .struct_size = (uint32_t)sizeof(tx),
      .msg_type = 3u,
    };
    if (ipc_send(30u, ch_h, &tx, NULL) != CAPY_ERR_CANCELED) f++;
  }
  shm_ipc_on_process_exit(30u);
  (void)ipc_channel_close(40u, ch_h);

  /* 6. Zero leaked objects, mappings, channels, or PMM pages! */
  shm_ipc_stats_get(&st);
  pmm_stats_get(&p1);
  if (st.active_objects != 0u || st.active_mappings != 0u ||
      st.active_channels != 0u || st.total_pages_charged != 0u) f++;
  if (p0.used_pages != p1.used_pages) f++;

  printf("[test_p11_shm_ipc] failures=%d\n", f);
  return f ? 1 : 0;
}
