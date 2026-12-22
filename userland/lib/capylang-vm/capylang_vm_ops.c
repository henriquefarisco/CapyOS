#include "internal/capylang_vm_internal.h"

#include <limits.h>

static uint32_t next_pow2_cap(uint32_t need) {
  uint32_t cap = 16u;
  while (cap < need) cap *= 2u;
  return cap;
}

static int alloc_heap_obj(struct capylang_vm *vm, uint32_t len, uint32_t tag,
                          uint32_t pc, uint32_t *out_handle) {
  uint32_t cap = next_pow2_cap(len);
  struct capylang_heap_obj *obj;
  uint32_t i;
  if (vm->heap_obj_count >= CAPYLANG_HEAP_OBJS_MAX ||
      cap > CAPYLANG_HEAP_SLOTS_MAX - vm->heap_slots_used) {
    return capylang_vm_fail(vm, CAPYLANG_ERR_OOM, pc, "heap arena full");
  }
  *out_handle = vm->heap_obj_count++;
  obj = &vm->heap_objs[*out_handle];
  obj->offset = vm->heap_slots_used;
  obj->len = len;
  obj->cap = cap;
  obj->tag = tag;
  vm->heap_slots_used += cap;
  for (i = 0u; i < cap; ++i) {
    vm->heap_slots[obj->offset + i].kind = CAPYLANG_VAL_NONE;
  }
  return CAPYLANG_OK;
}

static int ensure_array_cap(struct capylang_vm *vm, struct capylang_heap_obj *obj,
                            uint32_t need, uint32_t pc) {
  uint32_t new_cap, i;
  uint32_t new_off;
  if (need <= obj->cap) return CAPYLANG_OK;
  new_cap = next_pow2_cap(need);
  if (obj->offset + obj->cap == vm->heap_slots_used &&
      obj->offset + new_cap <= CAPYLANG_HEAP_SLOTS_MAX) {
    for (i = obj->cap; i < new_cap; ++i) {
      vm->heap_slots[obj->offset + i].kind = CAPYLANG_VAL_NONE;
    }
    vm->heap_slots_used = obj->offset + new_cap;
    obj->cap = new_cap;
    return CAPYLANG_OK;
  }
  if (new_cap > CAPYLANG_HEAP_SLOTS_MAX - vm->heap_slots_used) {
    return capylang_vm_fail(vm, CAPYLANG_ERR_OOM, pc, "array grow OOM");
  }
  new_off = vm->heap_slots_used;
  vm->heap_slots_used += new_cap;
  for (i = 0u; i < obj->len; ++i) {
    vm->heap_slots[new_off + i] = vm->heap_slots[obj->offset + i];
  }
  for (; i < new_cap; ++i) {
    vm->heap_slots[new_off + i].kind = CAPYLANG_VAL_NONE;
  }
  obj->offset = new_off;
  obj->cap = new_cap;
  return CAPYLANG_OK;
}

static int as_float(struct capylang_val v, double *out) {
  if (v.kind == CAPYLANG_VAL_FLOAT) {
    *out = v.float_val;
    return 0;
  }
  if (v.kind == CAPYLANG_VAL_INT) {
    *out = (double)v.int_val;
    return 0;
  }
  return -1;
}

static double float_rem(double x, double y) {
  double q;
  if (y == 0.0) return 0.0 / 0.0;
  q = (double)(int64_t)(x / y);
  return x - q * y;
}

int capylang_vm_exec_arith(struct capylang_vm *vm, uint8_t op, uint32_t pc) {
  struct capylang_val b, a, r;
  if (op == 0x35u) {
    if (capylang_vm_pop(vm, pc, &a) != 0) return vm->last_error;
    if (a.kind == CAPYLANG_VAL_INT) {
      a.int_val = (a.int_val == INT64_MIN) ? INT64_MIN : -a.int_val;
      return capylang_vm_push(vm, a);
    }
    if (a.kind == CAPYLANG_VAL_FLOAT) {
      a.float_val = -a.float_val;
      return capylang_vm_push(vm, a);
    }
    return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "neg type");
  }

  if (capylang_vm_pop(vm, pc, &b) != 0) return vm->last_error;
  if (capylang_vm_pop(vm, pc, &a) != 0) return vm->last_error;

  if (op == 0x30u && a.kind == CAPYLANG_VAL_STR && b.kind == CAPYLANG_VAL_STR) {
    if (capylang_vm_str_concat(vm, &a, &b, &r) != 0) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_OOM, pc, "str concat OOM");
    }
    return capylang_vm_push(vm, r);
  }

  if (op >= 0x36u && op <= 0x3Au) {
    uint32_t sh;
    if (a.kind != CAPYLANG_VAL_INT || b.kind != CAPYLANG_VAL_INT) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "bitop int");
    }
    r.kind = CAPYLANG_VAL_INT;
    r.bool_val = 0u;
    r.tag = 0u;
    r.float_val = 0.0;
    r.handle = 0u;
    sh = (uint32_t)b.int_val & 63u;
    if (op == 0x36u) r.int_val = a.int_val & b.int_val;
    else if (op == 0x37u) r.int_val = a.int_val | b.int_val;
    else if (op == 0x38u) r.int_val = a.int_val ^ b.int_val;
    else if (op == 0x39u) r.int_val = (int64_t)((uint64_t)a.int_val << sh);
    else if (a.int_val >= 0) r.int_val = (int64_t)((uint64_t)a.int_val >> sh);
    else r.int_val = (int64_t)(~((~(uint64_t)a.int_val) >> sh));
    return capylang_vm_push(vm, r);
  }

  if (a.kind == CAPYLANG_VAL_INT && b.kind == CAPYLANG_VAL_INT) {
    r.kind = CAPYLANG_VAL_INT;
    r.bool_val = 0u;
    r.tag = 0u;
    r.float_val = 0.0;
    r.handle = 0u;
    if (op == 0x30u) r.int_val = (int64_t)((uint64_t)a.int_val + (uint64_t)b.int_val);
    else if (op == 0x31u) r.int_val = (int64_t)((uint64_t)a.int_val - (uint64_t)b.int_val);
    else if (op == 0x32u) r.int_val = (int64_t)((uint64_t)a.int_val * (uint64_t)b.int_val);
    else if (op == 0x33u) {
      if (b.int_val == 0) return capylang_vm_fail(vm, CAPYLANG_ERR_DIV_BY_ZERO, pc, "div0");
      r.int_val = (a.int_val == INT64_MIN && b.int_val == -1) ? INT64_MIN : (a.int_val / b.int_val);
    } else {
      if (b.int_val == 0) return capylang_vm_fail(vm, CAPYLANG_ERR_DIV_BY_ZERO, pc, "mod0");
      r.int_val = (a.int_val == INT64_MIN && b.int_val == -1) ? 0 : (a.int_val % b.int_val);
    }
    return capylang_vm_push(vm, r);
  }

  {
    double fx = 0.0, fy = 0.0;
    if (as_float(a, &fx) != 0 || as_float(b, &fy) != 0) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "arith type");
    }
    r.kind = CAPYLANG_VAL_FLOAT;
    r.bool_val = 0u;
    r.tag = 0u;
    r.int_val = 0;
    r.handle = 0u;
    if (op == 0x30u) r.float_val = fx + fy;
    else if (op == 0x31u) r.float_val = fx - fy;
    else if (op == 0x32u) r.float_val = fx * fy;
    else if (op == 0x33u) r.float_val = fx / fy;
    else r.float_val = float_rem(fx, fy);
    return capylang_vm_push(vm, r);
  }
}

int capylang_vm_exec_cmp(struct capylang_vm *vm, uint8_t op, uint32_t pc) {
  struct capylang_val b, a, r;
  int res = 0;
  if (capylang_vm_pop(vm, pc, &b) != 0) return vm->last_error;
  if (capylang_vm_pop(vm, pc, &a) != 0) return vm->last_error;
  r.kind = CAPYLANG_VAL_BOOL;
  r.tag = 0u;
  r.int_val = 0;
  r.float_val = 0.0;
  r.handle = 0u;

  if (op == 0x40u || op == 0x41u) {
    if (a.kind == CAPYLANG_VAL_INT && b.kind == CAPYLANG_VAL_INT) res = (a.int_val == b.int_val);
    else if ((a.kind == CAPYLANG_VAL_FLOAT || a.kind == CAPYLANG_VAL_INT) &&
             (b.kind == CAPYLANG_VAL_FLOAT || b.kind == CAPYLANG_VAL_INT)) {
      double fx = 0.0, fy = 0.0;
      (void)as_float(a, &fx);
      (void)as_float(b, &fy);
      res = (fx == fy);
    } else if (a.kind == CAPYLANG_VAL_BOOL && b.kind == CAPYLANG_VAL_BOOL) {
      res = (a.bool_val == b.bool_val);
    } else if (a.kind == CAPYLANG_VAL_NONE && b.kind == CAPYLANG_VAL_NONE) {
      res = 1;
    } else if (a.kind == CAPYLANG_VAL_STR && b.kind == CAPYLANG_VAL_STR) {
      res = capylang_vm_str_eq_vals(vm, &a, &b);
    } else {
      return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "eq type");
    }
    r.bool_val = (uint8_t)(op == 0x40u ? res : !res);
    return capylang_vm_push(vm, r);
  }

  if (a.kind == CAPYLANG_VAL_INT && b.kind == CAPYLANG_VAL_INT) {
    if (op == 0x42u) res = a.int_val < b.int_val;
    else if (op == 0x43u) res = a.int_val <= b.int_val;
    else if (op == 0x44u) res = a.int_val > b.int_val;
    else res = a.int_val >= b.int_val;
  } else {
    double fx = 0.0, fy = 0.0;
    if (as_float(a, &fx) != 0 || as_float(b, &fy) != 0) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "ord type");
    }
    if (op == 0x42u) res = fx < fy;
    else if (op == 0x43u) res = fx <= fy;
    else if (op == 0x44u) res = fx > fy;
    else res = fx >= fy;
  }
  r.bool_val = (uint8_t)(res ? 1u : 0u);
  return capylang_vm_push(vm, r);
}

int capylang_vm_exec_agg(struct capylang_vm *vm, uint8_t op, uint32_t imm0,
                         uint32_t imm1, uint32_t pc) {
  struct capylang_val arr, idx, val, out;
  struct capylang_heap_obj *obj;
  uint32_t handle = 0u, i;

  if (op == 0x60u || op == 0x64u) {
    uint32_t count = (op == 0x60u) ? imm0 : imm1;
    uint32_t tag = (op == 0x60u) ? 0u : imm0;
    if (vm->sp < count) return capylang_vm_fail(vm, CAPYLANG_ERR_STACK_UNDERFLOW, pc, "agg");
    if (alloc_heap_obj(vm, count, tag, pc, &handle) != 0) return vm->last_error;
    obj = &vm->heap_objs[handle];
    for (i = 0u; i < count; ++i) {
      vm->heap_slots[obj->offset + i] = vm->stack[vm->sp - count + i];
    }
    vm->sp -= count;
    out.kind = (op == 0x60u) ? CAPYLANG_VAL_ARRAY : CAPYLANG_VAL_AGGREGATE;
    out.bool_val = 0u;
    out.tag = tag;
    out.int_val = 0;
    out.float_val = 0.0;
    out.handle = handle;
    return capylang_vm_push(vm, out);
  }
  if (op == 0x61u) {
    if (capylang_vm_pop(vm, pc, &idx) != 0 || capylang_vm_pop(vm, pc, &arr) != 0) return vm->last_error;
    if (arr.kind != CAPYLANG_VAL_ARRAY || idx.kind != CAPYLANG_VAL_INT) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "array_get");
    }
    obj = &vm->heap_objs[arr.handle];
    if (idx.int_val < 0 || (uint64_t)idx.int_val >= obj->len) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_INDEX_OOB, pc, "array_get oob");
    }
    return capylang_vm_push(vm, vm->heap_slots[obj->offset + (uint32_t)idx.int_val]);
  }
  if (op == 0x62u) {
    if (capylang_vm_pop(vm, pc, &val) != 0 || capylang_vm_pop(vm, pc, &idx) != 0 ||
        capylang_vm_pop(vm, pc, &arr) != 0) return vm->last_error;
    if (arr.kind != CAPYLANG_VAL_ARRAY || idx.kind != CAPYLANG_VAL_INT) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "array_set");
    }
    obj = &vm->heap_objs[arr.handle];
    if (idx.int_val < 0 || (uint64_t)idx.int_val >= obj->len) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_INDEX_OOB, pc, "array_set oob");
    }
    vm->heap_slots[obj->offset + (uint32_t)idx.int_val] = val;
    return capylang_vm_push(vm, arr);
  }
  if (op == 0x63u) {
    if (capylang_vm_pop(vm, pc, &arr) != 0) return vm->last_error;
    if (arr.kind != CAPYLANG_VAL_ARRAY) return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "len");
    out.kind = CAPYLANG_VAL_INT;
    out.int_val = (int64_t)vm->heap_objs[arr.handle].len;
    out.bool_val = 0u;
    out.tag = 0u;
    out.float_val = 0.0;
    out.handle = 0u;
    return capylang_vm_push(vm, out);
  }
  if (op == 0x65u) {
    if (capylang_vm_pop(vm, pc, &arr) != 0) return vm->last_error;
    if (arr.kind != CAPYLANG_VAL_AGGREGATE) return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "get_field");
    obj = &vm->heap_objs[arr.handle];
    if (imm0 >= obj->len) return capylang_vm_fail(vm, CAPYLANG_ERR_FIELD_OOB, pc, "field oob");
    return capylang_vm_push(vm, vm->heap_slots[obj->offset + imm0]);
  }
  if (op == 0x66u) {
    if (capylang_vm_pop(vm, pc, &arr) != 0) return vm->last_error;
    if (arr.kind != CAPYLANG_VAL_AGGREGATE) return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "get_tag");
    out.kind = CAPYLANG_VAL_INT;
    out.int_val = (int64_t)arr.tag;
    out.bool_val = 0u;
    out.tag = 0u;
    out.float_val = 0.0;
    out.handle = 0u;
    return capylang_vm_push(vm, out);
  }
  if (op == 0x67u) {
    if (capylang_vm_pop(vm, pc, &val) != 0 || capylang_vm_pop(vm, pc, &arr) != 0) return vm->last_error;
    if (arr.kind != CAPYLANG_VAL_ARRAY) return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "push");
    obj = &vm->heap_objs[arr.handle];
    if (ensure_array_cap(vm, obj, obj->len + 1u, pc) != 0) return vm->last_error;
    vm->heap_slots[obj->offset + obj->len++] = val;
    return capylang_vm_push(vm, arr);
  }
  if (op == 0x68u) {
    if (capylang_vm_pop(vm, pc, &arr) != 0) return vm->last_error;
    if (arr.kind != CAPYLANG_VAL_ARRAY) return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "pop");
    obj = &vm->heap_objs[arr.handle];
    if (obj->len == 0u) return capylang_vm_fail(vm, CAPYLANG_ERR_POP_EMPTY, pc, "pop empty");
    return capylang_vm_push(vm, vm->heap_slots[obj->offset + --obj->len]);
  }
  if (op == 0x69u) {
    uint32_t pos;
    if (capylang_vm_pop(vm, pc, &val) != 0 || capylang_vm_pop(vm, pc, &idx) != 0 ||
        capylang_vm_pop(vm, pc, &arr) != 0) return vm->last_error;
    if (arr.kind != CAPYLANG_VAL_ARRAY || idx.kind != CAPYLANG_VAL_INT) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "insert");
    }
    obj = &vm->heap_objs[arr.handle];
    if (idx.int_val < 0 || (uint64_t)idx.int_val > obj->len) {
      return capylang_vm_fail(vm, CAPYLANG_ERR_INDEX_OOB, pc, "insert oob");
    }
    pos = (uint32_t)idx.int_val;
    if (ensure_array_cap(vm, obj, obj->len + 1u, pc) != 0) return vm->last_error;
    for (i = obj->len; i > pos; --i) {
      vm->heap_slots[obj->offset + i] = vm->heap_slots[obj->offset + i - 1u];
    }
    vm->heap_slots[obj->offset + pos] = val;
    obj->len++;
    return capylang_vm_push(vm, arr);
  }
  if (capylang_vm_pop(vm, pc, &idx) != 0 || capylang_vm_pop(vm, pc, &arr) != 0) return vm->last_error;
  if (arr.kind != CAPYLANG_VAL_ARRAY || idx.kind != CAPYLANG_VAL_INT) {
    return capylang_vm_fail(vm, CAPYLANG_ERR_TYPE_MISMATCH, pc, "remove");
  }
  obj = &vm->heap_objs[arr.handle];
  if (idx.int_val < 0 || (uint64_t)idx.int_val >= obj->len) {
    return capylang_vm_fail(vm, CAPYLANG_ERR_INDEX_OOB, pc, "remove oob");
  }
  out = vm->heap_slots[obj->offset + (uint32_t)idx.int_val];
  for (i = (uint32_t)idx.int_val; i + 1u < obj->len; ++i) {
    vm->heap_slots[obj->offset + i] = vm->heap_slots[obj->offset + i + 1u];
  }
  obj->len--;
  return capylang_vm_push(vm, out);
}
