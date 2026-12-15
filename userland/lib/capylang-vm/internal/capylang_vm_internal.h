#ifndef CAPYLANG_VM_INTERNAL_H
#define CAPYLANG_VM_INTERNAL_H

#include "capylang/capylang_vm.h"

int capylang_str_eq(const char *a, const char *b);
int capylang_vm_str_eq_vals(const struct capylang_vm *vm,
                            const struct capylang_val *a,
                            const struct capylang_val *b);
int capylang_vm_str_concat(struct capylang_vm *vm,
                           const struct capylang_val *a,
                           const struct capylang_val *b,
                           struct capylang_val *out);

int capylang_vm_push(struct capylang_vm *vm, struct capylang_val v);
int capylang_vm_pop(struct capylang_vm *vm, uint32_t pc,
                    struct capylang_val *out);
int capylang_vm_fail(struct capylang_vm *vm, int err, uint32_t pc,
                     const char *detail);

int capylang_vm_exec_arith(struct capylang_vm *vm, uint8_t op, uint32_t pc);
int capylang_vm_exec_cmp(struct capylang_vm *vm, uint8_t op, uint32_t pc);
int capylang_vm_exec_agg(struct capylang_vm *vm, uint8_t op, uint32_t imm0,
                         uint32_t imm1, uint32_t pc);

#endif /* CAPYLANG_VM_INTERNAL_H */
