/* T16 (P16, Etapa 16B) — Revocable origin-stamped IPC control framing tests:
 * origin normalization, default ports, malformed rejection, opaque sandbox
 * isolation, supervisor-only navigate/revoke, stale nav_gen/origin rejection,
 * renderer anti-spoofing, ABI/size/flags errors, and process-exit cleanup. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/shm_ipc.h"
#include "kernel/syscall_native_abi.h"

int main(void) {
  int f = 0;
  struct capy_origin_id o1, o1_dup, o2, o_port, o_op1, o_op2, out_o;
  struct capy_gen_handle ctx, shm_h = {3u, 9u};
  struct capy_ipc_ctrl_frame fr, bad;

  capy_ipc_origin_init();

  /* 1. Normalization, default ports, scheme/host separation, malformed reject. */
  if (capy_ipc_origin_normalize("HTTPS", "Example.Test", 0u, 0u, 0u, &o1) != 0) f++;
  if (capy_ipc_origin_normalize("https", "example.test", 443u, 0u, 0u, &o1_dup) != 0) f++;
  if (capy_ipc_origin_normalize("http", "example.test", 0u, 0u, 0u, &o2) != 0) f++;
  if (capy_ipc_origin_normalize("https", "example.test", 8443u, 0u, 0u, &o_port) != 0) f++;
  if (!capy_ipc_origin_eq(&o1, &o1_dup)) f++;
  if (capy_ipc_origin_eq(&o1, &o2)) f++;
  if (capy_ipc_origin_eq(&o1, &o_port)) f++;
  if (capy_ipc_origin_normalize("https", "bad/path", 443u, 0u, 0u, &out_o) == 0) f++;
  if (capy_ipc_origin_normalize("1bad", "example.test", 80u, 0u, 0u, &out_o) == 0) f++;
  if (capy_ipc_origin_normalize("https", "example.test", 443u, 0x80u, 0u, &out_o) != CAPY_ERR_FLAGS) f++;

  /* 2. Opaque sandboxed origins never equal normal or distinct opaque origins. */
  if (capy_ipc_origin_normalize(NULL, NULL, 0u, CAPY_IPC_ORIGIN_OPAQUE, 0u, &o_op1) == 0) f++;
  if (capy_ipc_origin_normalize(NULL, NULL, 0u, CAPY_IPC_ORIGIN_OPAQUE, 101u, &o_op1) != 0) f++;
  if (capy_ipc_origin_normalize(NULL, NULL, 0u, CAPY_IPC_ORIGIN_OPAQUE, 202u, &o_op2) != 0) f++;
  if (capy_ipc_origin_eq(&o_op1, &o_op2)) f++;
  if (capy_ipc_origin_eq(&o_op1, &o1)) f++;
  if (!capy_ipc_origin_eq(&o_op1, &o_op1)) f++;

  /* 3. Supervisor-bound context creation and origin stamping. */
  if (capy_ipc_origin_ctx_create(10u, 10u, &o1, 1u, &ctx) == 0) f++;
  if (capy_ipc_origin_ctx_create(10u, 20u, &o1, 0u, &ctx) == 0) f++;
  if (capy_ipc_origin_ctx_create(10u, 20u, &o1, 1u, &ctx) != 0) f++;
  if (capy_ipc_origin_active_count() != 1u) f++;
  if (capy_ipc_ctrl_encode_origin_frame(99u, ctx, 1u, 0u, shm_h, 0u, 4096u, 0x1234u, &fr) != CAPY_ERR_ACCESS) f++;
  if (capy_ipc_ctrl_encode_origin_frame(20u, ctx, 1u, CAPY_IPC_FLAG_ACK, shm_h, 64u, 512u, 0xABCDu, &fr) != 0) f++;
  if (!capy_ipc_origin_eq(&fr.origin, &o1) || fr.nav_gen != 1u) f++;
  if (capy_ipc_ctrl_validate_frame(10u, ctx, &fr, 1u, &out_o) != 0 ||
      !capy_ipc_origin_eq(&out_o, &o1)) f++;
  if (capy_ipc_ctrl_validate_frame(99u, ctx, &fr, 1u, &out_o) != CAPY_ERR_ACCESS) f++;

  /* 4. Anti-spoof: tampered origin, wrong ABI, wrong size, unknown flags, overflow. */
  bad = fr;
  bad.origin = o2;
  if (capy_ipc_ctrl_validate_frame(10u, ctx, &bad, 1u, &out_o) != CAPY_ERR_ACCESS) f++;
  bad = fr;
  bad.abi_version = 99u;
  if (capy_ipc_ctrl_validate_frame(10u, ctx, &bad, 1u, &out_o) != CAPY_ERR_NOSYS) f++;
  bad = fr;
  bad.struct_size = (uint32_t)(sizeof(bad) - 4u);
  if (capy_ipc_ctrl_validate_frame(10u, ctx, &bad, 1u, &out_o) != CAPY_ERR_BADSIZE) f++;
  bad = fr;
  bad.flags = 0x40u;
  if (capy_ipc_ctrl_validate_frame(10u, ctx, &bad, 1u, &out_o) != CAPY_ERR_FLAGS) f++;
  bad = fr;
  bad.offset = UINT64_MAX - 10u;
  bad.length = 32u;
  if (capy_ipc_ctrl_validate_frame(10u, ctx, &bad, 1u, &out_o) != CAPY_ERR_BADSIZE) f++;

  /* 5. Renderer cannot navigate or revoke; supervisor navigation invalidates old frames. */
  if (capy_ipc_origin_ctx_navigate(20u, ctx, &o2, 2u) != CAPY_ERR_ACCESS) f++;
  if (capy_ipc_origin_ctx_revoke(20u, ctx) != CAPY_ERR_ACCESS) f++;
  if (capy_ipc_origin_ctx_navigate(10u, ctx, &o2, 1u) != CAPY_ERR_STALE) f++;
  if (capy_ipc_origin_ctx_navigate(10u, ctx, &o2, 2u) != 0) f++;
  if (capy_ipc_ctrl_validate_frame(10u, ctx, &fr, 0u, &out_o) != CAPY_ERR_STALE) f++;
  if (capy_ipc_ctrl_encode_origin_frame(20u, ctx, 2u, 0u, shm_h, 0u, 64u, 0u, &fr) != 0) f++;
  if (capy_ipc_ctrl_validate_frame(10u, ctx, &fr, 2u, &out_o) != 0 ||
      !capy_ipc_origin_eq(&out_o, &o2)) f++;

  /* 6. Revoke & process exit cleanup. */
  if (capy_ipc_origin_ctx_revoke(10u, ctx) != 0) f++;
  if (capy_ipc_origin_active_count() != 0u) f++;
  if (capy_ipc_ctrl_encode_origin_frame(20u, ctx, 2u, 0u, shm_h, 0u, 64u, 0u, &fr) != CAPY_ERR_STALE) f++;
  if (capy_ipc_ctrl_validate_frame(10u, ctx, &fr, 2u, &out_o) != CAPY_ERR_STALE) f++;

  if (capy_ipc_origin_ctx_create(30u, 40u, &o_op1, 1u, &ctx) != 0) f++;
  if (capy_ipc_origin_active_count() != 1u) f++;
  capy_ipc_origin_on_process_exit(40u);
  if (capy_ipc_origin_active_count() != 0u) f++;
  if (capy_ipc_origin_ctx_revoke(30u, ctx) != CAPY_ERR_STALE) f++;

  printf("[test_p16_ipc_origin_ctrl] failures=%d\n", f);
  return f ? 1 : 0;
}
