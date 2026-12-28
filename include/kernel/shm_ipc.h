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

/* Wave 15: versioned SHM/IPC control syscalls (SYS_SHM_CTL=70, SYS_IPC_CTL=71). */
#define CAPY_SHM_CTL_ABI_VERSION 1u
#define CAPY_SHM_CTL_OP_GRANT    1u
#define CAPY_SHM_CTL_OP_REVOKE   2u

struct capy_shm_ctl_req {
  uint32_t abi_version;
  uint32_t struct_size;
  uint32_t op;
  uint32_t flags;
  uint32_t shm_id;
  uint32_t shm_gen;
  uint32_t target_pid;
  uint32_t perms;
};

#define CAPY_IPC_CTL_ABI_VERSION 1u
#define CAPY_IPC_CTL_OP_CREATE   1u
#define CAPY_IPC_CTL_OP_ACK      2u
#define CAPY_IPC_CTL_OP_CANCEL   3u
#define CAPY_IPC_CTL_OP_CLOSE    4u

struct capy_ipc_ctl_req {
  uint32_t abi_version;
  uint32_t struct_size;
  uint32_t op;
  uint32_t flags;
  uint32_t ch_id;
  uint32_t ch_gen;
  uint32_t peer_pid;
  uint32_t reserved;
  uint64_t seq;
  uint64_t out_handle_ptr;
};

struct syscall_frame;
int64_t sys_shm_ctl(struct syscall_frame *f);
int64_t sys_ipc_ctl(struct syscall_frame *f);
void syscall_shm_ipc_ctl_register(void);

/* P16 (Etapa 16B): revocable, origin-stamped IPC control framing helpers for
 * supervisor <-> renderer tab isolation. Renderers cannot spoof or override
 * the supervisor-bound origin tuple or navigation generation. */
#define CAPY_ORIGIN_SCHEME_MAX    16u
#define CAPY_ORIGIN_HOST_MAX      96u
#define CAPY_IPC_CTRL_ABI_VERSION 1u
#define CAPY_IPC_ORIGIN_OPAQUE    0x01u
#define CAPY_IPC_CTRL_MAX_CTXS    64u

struct capy_origin_id {
  uint32_t flags;        /* CAPY_IPC_ORIGIN_OPAQUE for sandbox/unique origins */
  uint16_t port;         /* effective port (e.g. 80, 443, or explicit) */
  uint16_t reserved;
  uint64_t opaque_nonce; /* unique per opaque origin context */
  char scheme[CAPY_ORIGIN_SCHEME_MAX];
  char host[CAPY_ORIGIN_HOST_MAX];
};

struct capy_ipc_ctrl_frame {
  uint32_t abi_version;
  uint32_t struct_size;
  uint32_t msg_type;
  uint32_t flags;
  uint32_t ctx_id;
  uint32_t origin_gen;
  uint64_t nav_gen;
  uint32_t shm_id;
  uint32_t shm_gen;
  uint64_t offset;
  uint64_t length;
  uint32_t payload_checksum;
  uint32_t reserved;
  struct capy_origin_id origin;
};

void capy_ipc_origin_init(void);
int capy_ipc_origin_normalize(const char *scheme, const char *host,
                              uint16_t port, uint32_t flags,
                              uint64_t opaque_nonce,
                              struct capy_origin_id *out);
int capy_ipc_origin_eq(const struct capy_origin_id *a,
                       const struct capy_origin_id *b);
int capy_ipc_origin_ctx_create(uint32_t supervisor_pid, uint32_t renderer_pid,
                               const struct capy_origin_id *origin,
                               uint64_t nav_gen,
                               struct capy_gen_handle *out_ctx);
int capy_ipc_origin_ctx_navigate(uint32_t caller_pid,
                                 struct capy_gen_handle ctx,
                                 const struct capy_origin_id *new_origin,
                                 uint64_t new_nav_gen);
int capy_ipc_origin_ctx_revoke(uint32_t caller_pid, struct capy_gen_handle ctx);
int capy_ipc_ctrl_encode_origin_frame(uint32_t caller_pid,
                                      struct capy_gen_handle ctx,
                                      uint32_t msg_type, uint32_t flags,
                                      struct capy_gen_handle shm_h,
                                      uint64_t offset, uint64_t length,
                                      uint32_t payload_checksum,
                                      struct capy_ipc_ctrl_frame *out_frame);
int capy_ipc_ctrl_validate_frame(uint32_t receiver_pid,
                                 struct capy_gen_handle ctx,
                                 const struct capy_ipc_ctrl_frame *frame,
                                 uint64_t expected_nav_gen,
                                 struct capy_origin_id *out_origin);
void capy_ipc_origin_on_process_exit(uint32_t pid);
uint32_t capy_ipc_origin_active_count(void);

#endif /* KERNEL_SHM_IPC_H */
