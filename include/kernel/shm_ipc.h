#ifndef KERNEL_SHM_IPC_H
#define KERNEL_SHM_IPC_H

#include "kernel/syscall_native_abi.h"

#include <stddef.h>
#include <stdint.h>

#define SHM_MAX_OBJECTS      64u
#define SHM_MAX_GRANTS       8u
#define SHM_MAX_MAPPINGS     256u
#define SHM_MAX_SIZE_BYTES   (16u * 1024u * 1024u)

#define SHM_PERM_READ        0x01u
#define SHM_PERM_WRITE       0x02u
#define SHM_PERM_MAP         0x04u
#define SHM_PERM_TRANSFER    0x08u
#define SHM_PERM_VALID_MASK  0x0Fu
/* Deliberately no SHM_PERM_EXEC: shared memory is always mapped NX. */

#define IPC_MAX_CHANNELS     32u
#define IPC_RING_CAP         32u
#define CAPY_IPC_ABI_VERSION 1u
#define CAPY_IPC_FLAG_ACK    0x01u /* explicit consumer ack returns credit */

struct capy_ipc_msg_hdr {
  uint32_t abi_version;
  uint32_t struct_size;
  uint32_t msg_type;
  uint32_t flags;
  uint64_t seq;
  uint32_t shm_id;
  uint32_t shm_gen;
  uint64_t offset;
  uint64_t length;
  uint32_t checksum;
  uint32_t reserved;
};

struct shm_ipc_stats {
  uint32_t active_objects;
  uint32_t active_mappings;
  uint32_t active_channels;
  uint32_t total_pages_charged;
};

/* Initializes SHM/IPC tables and registers process teardown cleanup. */
void shm_ipc_init(void);

/* Shared-memory object lifecycle (kernel/host-testable core API). */
int shm_create(uint32_t owner_pid, uint32_t container_id, uint64_t size,
               uint32_t perms, struct capy_gen_handle *out_handle);
int shm_grant(uint32_t caller_pid, struct capy_gen_handle handle,
              uint32_t target_pid, uint32_t perms);
int shm_map(uint32_t caller_pid, struct capy_gen_handle handle,
            uint32_t req_perms, uint64_t *out_va);
int shm_unmap(uint32_t caller_pid, struct capy_gen_handle handle, uint64_t va);
int shm_revoke(uint32_t caller_pid, struct capy_gen_handle handle);
int shm_get_frame(uint32_t caller_pid, struct capy_gen_handle handle,
                  uint64_t page_index, uint64_t *out_phys);
int shm_query_size(struct capy_gen_handle handle, uint64_t *out_size,
                   uint32_t *out_refs);

/* Versioned bounded-ring IPC channel API. */
int ipc_channel_create(uint32_t peer_a, uint32_t peer_b,
                       struct capy_gen_handle *out_handle);
int ipc_send(uint32_t sender_pid, struct capy_gen_handle ch,
             const struct capy_ipc_msg_hdr *msg, uint64_t *out_seq);
int ipc_recv(uint32_t receiver_pid, struct capy_gen_handle ch,
             struct capy_ipc_msg_hdr *out_msg);
int ipc_ack_buffer(uint32_t receiver_pid, struct capy_gen_handle ch,
                   uint64_t seq);
int ipc_channel_cancel(uint32_t caller_pid, struct capy_gen_handle ch);
int ipc_channel_close(uint32_t caller_pid, struct capy_gen_handle ch);

/* Teardown hook invoked on process exit/destroy (idempotent). */
void shm_ipc_on_process_exit(uint32_t pid);

/* Diagnostics for quota accounting and leak verification. */
void shm_ipc_stats_get(struct shm_ipc_stats *out);

/* Registers SYS_SHM_CREATE (63), SYS_SHM_MAP (64), SYS_SHM_UNMAP (65),
 * SYS_IPC_SEND (66), and SYS_IPC_RECV (67). */
void syscall_shm_ipc_register(void);

#endif /* KERNEL_SHM_IPC_H */
