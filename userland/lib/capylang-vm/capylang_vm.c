#include "internal/capylang_vm_internal.h"

#define MAX_CALL_DEPTH 64u

static uint32_t rd_u32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static struct capylang_val val_none(void) {
  struct capylang_val v;
  v.kind = CAPYLANG_VAL_NONE;
  v.bool_val = 0u;
  v.tag = 0u;
  v.int_val = 0;
  v.float_val = 0.0;
  v.handle = 0u;
  return v;
}

const char *capylang_err_code(int err) {
  switch (err) {
    case CAPYLANG_OK: return "OK";
    case CAPYLANG_ERR_STACK_UNDERFLOW: return "V0001";
    case CAPYLANG_ERR_LOCAL_OOB: return "V0002";
    case CAPYLANG_ERR_CONST_OOB: return "V0003";
    case CAPYLANG_ERR_JUMP_OOB: return "V0004";
    case CAPYLANG_ERR_TYPE_MISMATCH: return "V0005";
    case CAPYLANG_ERR_DIV_BY_ZERO: return "V0006";
    case CAPYLANG_ERR_BUDGET_EXHAUSTED: return "V0007";
    case CAPYLANG_ERR_UNKNOWN_FUNCTION: return "V0008";
    case CAPYLANG_ERR_MALFORMED_MODULE: return "V0009";
    case CAPYLANG_ERR_EXPECTED_BOOL: return "V0010";
    case CAPYLANG_ERR_CALL_OVERFLOW: return "V0011";
    case CAPYLANG_ERR_UNKNOWN_FN_IDX: return "V0012";
    case CAPYLANG_ERR_ARITY_MISMATCH: return "V0013";
    case CAPYLANG_ERR_UNKNOWN_IMPORT: return "V0014";
    case CAPYLANG_ERR_UNRESOLVED_IMPORT: return "V0015";
    case CAPYLANG_ERR_HOST_CALL_FAILED: return "V0016";
    case CAPYLANG_ERR_INDEX_OOB: return "V0017";
    case CAPYLANG_ERR_FIELD_OOB: return "V0018";
    case CAPYLANG_ERR_POP_EMPTY: return "V0019";
    default: return "V0099";
  }
}

int capylang_str_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

int capylang_vm_fail(struct capylang_vm *vm, int err, uint32_t pc,
                     const char *detail) {
  size_t i = 0u;
  vm->last_error = err;
  vm->last_pc = pc;
  if (detail) {
    while (detail[i] && i + 1u < sizeof(vm->error_detail)) {
      vm->error_detail[i] = detail[i];
      i++;
    }
  }
  vm->error_detail[i] = '\0';
  return err;
}

int capylang_vm_make_str(struct capylang_vm *vm, const char *s, size_t len,
                         struct capylang_val *out) {
  struct capylang_str_desc *d;
  size_t i;
  if (!vm || !out) return -1;
  if (vm->str_count >= CAPYLANG_STR_MAX ||
      len + 1u > CAPYLANG_STR_ARENA_BYTES - vm->str_arena_used) {
    return -1;
  }
  out->kind = CAPYLANG_VAL_STR;
  out->bool_val = 0u;
  out->tag = 0u;
  out->int_val = 0;
  out->float_val = 0.0;
  out->handle = vm->str_count++;
  d = &vm->strings[out->handle];
  d->offset = vm->str_arena_used;
  d->len = (uint32_t)len;
  for (i = 0u; i < len; ++i) vm->str_arena[d->offset + i] = (uint8_t)s[i];
  vm->str_arena[d->offset + len] = '\0';
  vm->str_arena_used += (uint32_t)len + 1u;
  return 0;
}

const char *capylang_vm_str_data(const struct capylang_vm *vm,
                                 const struct capylang_val *v,
                                 size_t *out_len) {
  if (!vm || !v || v->kind != CAPYLANG_VAL_STR || v->handle >= vm->str_count) {
    if (out_len) *out_len = 0u;
    return "";
  }
  if (out_len) *out_len = vm->strings[v->handle].len;
  return (const char *)(vm->str_arena + vm->strings[v->handle].offset);
}

int capylang_vm_str_eq_vals(const struct capylang_vm *vm,
                            const struct capylang_val *a,
                            const struct capylang_val *b) {
  size_t la = 0u, lb = 0u, i;
  const char *sa = capylang_vm_str_data(vm, a, &la);
  const char *sb = capylang_vm_str_data(vm, b, &lb);
  if (la != lb) return 0;
  for (i = 0u; i < la; ++i) {
    if (sa[i] != sb[i]) return 0;
  }
  return 1;
}

int capylang_vm_str_concat(struct capylang_vm *vm,
                           const struct capylang_val *a,
                           const struct capylang_val *b,
                           struct capylang_val *out) {
  size_t la = 0u, lb = 0u, i;
  const char *sa = capylang_vm_str_data(vm, a, &la);
  const char *sb = capylang_vm_str_data(vm, b, &lb);
  struct capylang_str_desc *d;
  if (vm->str_count >= CAPYLANG_STR_MAX ||
      la + lb + 1u > CAPYLANG_STR_ARENA_BYTES - vm->str_arena_used) {
    return -1;
  }
  out->kind = CAPYLANG_VAL_STR;
  out->bool_val = 0u;
  out->tag = 0u;
  out->int_val = 0;
  out->float_val = 0.0;
  out->handle = vm->str_count++;
  d = &vm->strings[out->handle];
  d->offset = vm->str_arena_used;
  d->len = (uint32_t)(la + lb);
  for (i = 0u; i < la; ++i) vm->str_arena[d->offset + i] = (uint8_t)sa[i];
  for (i = 0u; i < lb; ++i) vm->str_arena[d->offset + la + i] = (uint8_t)sb[i];
  vm->str_arena[d->offset + la + lb] = '\0';
  vm->str_arena_used += (uint32_t)(la + lb + 1u);
  return 0;
}

int capylang_vm_push(struct capylang_vm *vm, struct capylang_val v) {
  if (vm->sp >= CAPYLANG_STACK_CAP) {
    return capylang_vm_fail(vm, CAPYLANG_ERR_OOM, vm->last_pc, "stack full");
  }
  vm->stack[vm->sp++] = v;
  return CAPYLANG_OK;
}

int capylang_vm_pop(struct capylang_vm *vm, uint32_t pc,
                    struct capylang_val *out) {
  if (vm->sp == 0u) return capylang_vm_fail(vm, CAPYLANG_ERR_STACK_UNDERFLOW, pc, "underflow");
  *out = vm->stack[--vm->sp];
  return CAPYLANG_OK;
}

void capylang_vm_init(struct capylang_vm *vm, const struct capylang_module *mod,
                      capylang_host_fn host_fn, void *host_ctx,
                      uint64_t fuel_limit) {
  if (!vm) return;
  vm->mod = mod;
  vm->host_fn = host_fn;
  vm->host_ctx = host_ctx;
  vm->fuel_limit = fuel_limit ? fuel_limit : CAPYLANG_DEFAULT_FUEL;
  vm->fuel_remaining = vm->fuel_limit;
  vm->fuel_used = 0u;
  vm->last_error = CAPYLANG_OK;
  vm->last_pc = 0u;
  vm->error_detail[0] = '\0';
  vm->sp = 0u;
  vm->frame_count = 0u;
  vm->locals_used = 0u;
  vm->str_arena_used = 0u;
  vm->str_count = 0u;
  vm->heap_obj_count = 0u;
  vm->heap_slots_used = 0u;
}

static int push_frame(struct capylang_vm *vm, uint32_t fn_idx, uint32_t argc,
                      uint32_t call_pc) {
  const struct capylang_func_entry *fn;
  uint32_t i, base;
  if (fn_idx >= vm->mod->func_count) {
    return capylang_vm_fail(vm, CAPYLANG_ERR_UNKNOWN_FN_IDX, call_pc, "fn idx");
  }
  fn = &vm->mod->funcs[fn_idx];
  if (argc > fn->locals_count) {
    return capylang_vm_fail(vm, CAPYLANG_ERR_ARITY_MISMATCH, call_pc, "arity");
  }
  if (vm->sp < argc) {
    return capylang_vm_fail(vm, CAPYLANG_ERR_STACK_UNDERFLOW, call_pc, "call args");
  }
  if (vm->frame_count >= MAX_CALL_DEPTH) {
    return capylang_vm_fail(vm, CAPYLANG_ERR_CALL_OVERFLOW, call_pc, "call depth");
  }
  if (fn->locals_count > CAPYLANG_LOCALS_POOL - vm->locals_used) {
    return capylang_vm_fail(vm, CAPYLANG_ERR_OOM, call_pc, "locals OOM");
  }
  base = vm->locals_used;
  vm->locals_used += fn->locals_count;
  for (i = 0u; i < argc; ++i) {
    vm->locals_pool[base + i] = vm->stack[vm->sp - argc + i];
  }
  for (; i < fn->locals_count; ++i) vm->locals_pool[base + i] = val_none();
  vm->sp -= argc;
  vm->frames[vm->frame_count].func_idx = fn_idx;
  vm->frames[vm->frame_count].pc = 0u;
  vm->frames[vm->frame_count].locals_base = base;
  vm->frames[vm->frame_count].locals_count = fn->locals_count;
  vm->frame_count++;
  return CAPYLANG_OK;
}

int capylang_vm_run(struct capylang_vm *vm, const char *entry_name,
                    struct capylang_val *out_ret) {
  uint32_t entry_idx = 0u, i;
  int found = 0;
  if (!vm || !vm->mod || !entry_name) return CAPYLANG_ERR_MALFORMED_MODULE;
  for (i = 0u; i < vm->mod->func_count; ++i) {
    if (capylang_str_eq(vm->mod->funcs[i].name, entry_name)) {
      entry_idx = i;
      found = 1;
      break;
    }
  }
  if (!found) return capylang_vm_fail(vm, CAPYLANG_ERR_UNKNOWN_FUNCTION, 0u, entry_name);
  if (push_frame(vm, entry_idx, 0u, 0u) != 0) return vm->last_error;

  for (;;) {
    struct capylang_frame *cur = &vm->frames[vm->frame_count - 1u];
    const struct capylang_func_entry *fn = &vm->mod->funcs[cur->func_idx];
    uint32_t pc = cur->pc;
    uint8_t op;
    struct capylang_val v;

    if (pc >= fn->code_len) {
      v = (vm->sp > 0u) ? vm->stack[--vm->sp] : val_none();
      vm->locals_used = cur->locals_base;
      vm->frame_count--;
      if (vm->frame_count == 0u) {
        if (out_ret) *out_ret = v;
        return CAPYLANG_OK;
      }
      if (capylang_vm_push(vm, v) != 0) return vm->last_error;
      continue;
    }

    if (vm->fuel_remaining == 0u) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_BUDGET_EXHAUSTED, pc, "fuel");
    }
    vm->fuel_remaining--;
    vm->fuel_used++;
    op = fn->code[pc];

    if (op == 0x00u) { cur->pc = pc + 1u; }
    else if (op == 0x01u) {
      if (capylang_vm_pop(vm, pc, &v) != 0) return vm->last_error;
      cur->pc = pc + 1u;
    } else if (op == 0x10u) {
      uint32_t idx;
      if (pc + 5u > fn->code_len) return capylang_vm_fail(vm, CAPYLANG_ERR_MALFORMED_MODULE, pc, "imm");
      idx = rd_u32(fn->code + pc + 1u);
      if (idx >= vm->mod->const_count) return capylang_vm_fail(vm, CAPYLANG_ERR_CONST_OOB, pc, "const");
      v = val_none();
      if (vm->mod->consts[idx].kind == CAPYLANG_VAL_INT) {
        v.kind = CAPYLANG_VAL_INT;
        v.int_val = vm->mod->consts[idx].int_val;
      } else if (vm->mod->consts[idx].kind == CAPYLANG_VAL_FLOAT) {
        v.kind = CAPYLANG_VAL_FLOAT;
        v.float_val = vm->mod->consts[idx].float_val;
      } else if (capylang_vm_make_str(vm, (const char *)vm->mod->consts[idx].str_ptr,
                                      vm->mod->consts[idx].str_len, &v) != 0) {
        return capylang_vm_fail(vm, CAPYLANG_ERR_OOM, pc, "str const OOM");
      }
      if (capylang_vm_push(vm, v) != 0) return vm->last_error;
      cur->pc = pc + 5u;
    } else if (op == 0x11u || op == 0x12u || op == 0x13u) {
      v = val_none();
      if (op != 0x13u) { v.kind = CAPYLANG_VAL_BOOL; v.bool_val = (op == 0x11u) ? 1u : 0u; }
      if (capylang_vm_push(vm, v) != 0) return vm->last_error;
      cur->pc = pc + 1u;
    } else if (op == 0x20u || op == 0x21u) {
      uint32_t idx;
      if (pc + 5u > fn->code_len) return capylang_vm_fail(vm, CAPYLANG_ERR_MALFORMED_MODULE, pc, "imm");
      idx = rd_u32(fn->code + pc + 1u);
      if (idx >= cur->locals_count) return capylang_vm_fail(vm, CAPYLANG_ERR_LOCAL_OOB, pc, "local");
      if (op == 0x20u) {
        if (capylang_vm_push(vm, vm->locals_pool[cur->locals_base + idx]) != 0) return vm->last_error;
      } else {
        if (capylang_vm_pop(vm, pc, &v) != 0) return vm->last_error;
        vm->locals_pool[cur->locals_base + idx] = v;
      }
      cur->pc = pc + 5u;
    } else if (op >= 0x30u && op <= 0x3Au) {
      if (capylang_vm_exec_arith(vm, op, pc) != 0) return vm->last_error;
      cur->pc = pc + 1u;
    } else if (op >= 0x40u && op <= 0x45u) {
      if (capylang_vm_exec_cmp(vm, op, pc) != 0) return vm->last_error;
      cur->pc = pc + 1u;
    } else if (op == 0x50u || op == 0x51u) {
      if (capylang_vm_pop(vm, pc, &v) != 0) return vm->last_error;
      if (op == 0x50u) {
        if (v.kind != CAPYLANG_VAL_BOOL) return capylang_vm_fail(vm, CAPYLANG_ERR_EXPECTED_BOOL, pc, "not");
        v.bool_val = (uint8_t)!v.bool_val;
      } else {
        if (v.kind != CAPYLANG_VAL_INT) return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "bnot");
        v.int_val = ~v.int_val;
      }
      if (capylang_vm_push(vm, v) != 0) return vm->last_error;
      cur->pc = pc + 1u;
    } else if (op >= 0x60u && op <= 0x6Au) {
      uint32_t imm0 = 0u, imm1 = 0u, width = 1u;
      if (op == 0x60u || op == 0x65u) {
        if (pc + 5u > fn->code_len) return capylang_vm_fail(vm, CAPYLANG_ERR_MALFORMED_MODULE, pc, "imm");
        imm0 = rd_u32(fn->code + pc + 1u);
        width = 5u;
      } else if (op == 0x64u) {
        if (pc + 9u > fn->code_len) return capylang_vm_fail(vm, CAPYLANG_ERR_MALFORMED_MODULE, pc, "imm");
        imm0 = rd_u32(fn->code + pc + 1u);
        imm1 = rd_u32(fn->code + pc + 5u);
        width = 9u;
      }
      if (capylang_vm_exec_agg(vm, op, imm0, imm1, pc) != 0) return vm->last_error;
      cur->pc = pc + width;
    } else if (op == 0x70u || op == 0x71u) {
      int32_t rel;
      int64_t target;
      if (pc + 5u > fn->code_len) return capylang_vm_fail(vm, CAPYLANG_ERR_MALFORMED_MODULE, pc, "imm");
      rel = (int32_t)rd_u32(fn->code + pc + 1u);
      target = (int64_t)(pc + 5u) + (int64_t)rel;
      if (op == 0x71u) {
        if (capylang_vm_pop(vm, pc, &v) != 0) return vm->last_error;
        if (v.kind != CAPYLANG_VAL_BOOL) return capylang_vm_fail(vm, CAPYLANG_ERR_EXPECTED_BOOL, pc, "jmp");
        if (v.bool_val) { cur->pc = pc + 5u; continue; }
      }
      if (target < 0 || (uint64_t)target >= fn->code_len) {
        return capylang_vm_fail(vm, CAPYLANG_ERR_JUMP_OOB, pc, "jump oob");
      }
      cur->pc = (uint32_t)target;
    } else if (op == 0x80u) {
      uint32_t fn_idx, argc;
      if (pc + 9u > fn->code_len) return capylang_vm_fail(vm, CAPYLANG_ERR_MALFORMED_MODULE, pc, "call");
      fn_idx = rd_u32(fn->code + pc + 1u);
      argc = rd_u32(fn->code + pc + 5u);
      cur->pc = pc + 9u;
      if (push_frame(vm, fn_idx, argc, pc) != 0) return vm->last_error;
    } else if (op == 0x81u) {
      v = (vm->sp > 0u) ? vm->stack[--vm->sp] : val_none();
      vm->locals_used = cur->locals_base;
      vm->frame_count--;
      if (vm->frame_count == 0u) {
        if (out_ret) *out_ret = v;
        return CAPYLANG_OK;
      }
      if (capylang_vm_push(vm, v) != 0) return vm->last_error;
    } else if (op == 0x82u) {
      uint32_t imp_idx, argc;
      char h_err[96];
      const struct capylang_import_entry *imp;
      if (pc + 9u > fn->code_len) return capylang_vm_fail(vm, CAPYLANG_ERR_MALFORMED_MODULE, pc, "host");
      imp_idx = rd_u32(fn->code + pc + 1u);
      argc = rd_u32(fn->code + pc + 5u);
      if (imp_idx >= vm->mod->import_count) return capylang_vm_fail(vm, CAPYLANG_ERR_UNKNOWN_IMPORT, pc, "import");
      if (vm->sp < argc) return capylang_vm_fail(vm, CAPYLANG_ERR_STACK_UNDERFLOW, pc, "host args");
      if (!vm->host_fn) return capylang_vm_fail(vm, CAPYLANG_ERR_UNRESOLVED_IMPORT, pc, "no host");
      imp = &vm->mod->imports[imp_idx];
      v = val_none();
      h_err[0] = '\0';
      vm->sp -= argc;
      int hrc = vm->host_fn(vm->host_ctx, imp->module, imp->symbol,
                            &vm->stack[vm->sp], argc, &v, h_err, sizeof(h_err), vm);
      if (hrc == CAPYLANG_ERR_UNRESOLVED_IMPORT) {
        return capylang_vm_fail(vm, CAPYLANG_ERR_UNRESOLVED_IMPORT, pc, imp->symbol);
      }
      if (hrc != CAPYLANG_OK) {
        return capylang_vm_fail(vm, CAPYLANG_ERR_HOST_CALL_FAILED, pc,
                                h_err[0] ? h_err : "host failed");
      }
      if (capylang_vm_push(vm, v) != 0) return vm->last_error;
      cur->pc = pc + 9u;
    } else {
      return capylang_vm_fail(vm, CAPYLANG_ERR_MALFORMED_MODULE, pc, "bad opcode");
    }
  }
}
