#ifndef CAPYLANG_VM_H
#define CAPYLANG_VM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAPYLANG_HEADER_SIZE 32u
#define CAPYLANG_MAX_CONSTS 512u
#define CAPYLANG_MAX_FUNCS 128u
#define CAPYLANG_MAX_IMPORTS 64u
#define CAPYLANG_MAX_NAME_LEN 96u

#define CAPYLANG_STACK_CAP 1024u
#define CAPYLANG_FRAMES_MAX 64u
#define CAPYLANG_LOCALS_POOL 4096u
#define CAPYLANG_STR_ARENA_BYTES 65536u
#define CAPYLANG_STR_MAX 1024u
#define CAPYLANG_HEAP_OBJS_MAX 512u
#define CAPYLANG_HEAP_SLOTS_MAX 16384u

#define CAPYLANG_DEFAULT_FUEL 5000000ULL

enum capylang_err {
  CAPYLANG_OK = 0,
  CAPYLANG_ERR_STACK_UNDERFLOW = 1,   /* V0001 */
  CAPYLANG_ERR_LOCAL_OOB = 2,         /* V0002 */
  CAPYLANG_ERR_CONST_OOB = 3,         /* V0003 */
  CAPYLANG_ERR_JUMP_OOB = 4,          /* V0004 */
  CAPYLANG_ERR_TYPE_MISMATCH = 5,     /* V0005 */
  CAPYLANG_ERR_DIV_BY_ZERO = 6,       /* V0006 */
  CAPYLANG_ERR_BUDGET_EXHAUSTED = 7,  /* V0007 */
  CAPYLANG_ERR_UNKNOWN_FUNCTION = 8,  /* V0008 */
  CAPYLANG_ERR_MALFORMED_MODULE = 9,  /* V0009 */
  CAPYLANG_ERR_EXPECTED_BOOL = 10,    /* V0010 */
  CAPYLANG_ERR_CALL_OVERFLOW = 11,    /* V0011 */
  CAPYLANG_ERR_UNKNOWN_FN_IDX = 12,   /* V0012 */
  CAPYLANG_ERR_ARITY_MISMATCH = 13,   /* V0013 */
  CAPYLANG_ERR_UNKNOWN_IMPORT = 14,   /* V0014 */
  CAPYLANG_ERR_UNRESOLVED_IMPORT = 15,/* V0015 */
  CAPYLANG_ERR_HOST_CALL_FAILED = 16, /* V0016 */
  CAPYLANG_ERR_INDEX_OOB = 17,        /* V0017 */
  CAPYLANG_ERR_FIELD_OOB = 18,        /* V0018 */
  CAPYLANG_ERR_POP_EMPTY = 19,        /* V0019 */
  CAPYLANG_ERR_OOM = 20               /* VM fixed-arena exhausted */
};

enum capylang_val_kind {
  CAPYLANG_VAL_NONE = 0,
  CAPYLANG_VAL_BOOL = 1,
  CAPYLANG_VAL_INT = 2,
  CAPYLANG_VAL_FLOAT = 3,
  CAPYLANG_VAL_STR = 4,
  CAPYLANG_VAL_ARRAY = 5,
  CAPYLANG_VAL_AGGREGATE = 6
};

struct capylang_val {
  uint8_t kind;
  uint8_t bool_val;
  uint32_t tag;
  int64_t int_val;
  double float_val;
  uint32_t handle;
};

struct capylang_const_entry {
  uint8_t kind;
  int64_t int_val;
  double float_val;
  const uint8_t *str_ptr;
  uint32_t str_len;
};

struct capylang_func_entry {
  char name[CAPYLANG_MAX_NAME_LEN];
  uint32_t locals_count;
  const uint8_t *code;
  uint32_t code_len;
};

struct capylang_import_entry {
  char module[CAPYLANG_MAX_NAME_LEN];
  char symbol[CAPYLANG_MAX_NAME_LEN];
};

struct capylang_module {
  uint16_t bc_version;
  uint16_t abi_version;
  uint32_t body_length;
  uint8_t checksum[16];
  uint32_t const_count;
  uint32_t func_count;
  uint32_t import_count;
  struct capylang_const_entry consts[CAPYLANG_MAX_CONSTS];
  struct capylang_func_entry funcs[CAPYLANG_MAX_FUNCS];
  struct capylang_import_entry imports[CAPYLANG_MAX_IMPORTS];
};

struct capylang_frame {
  uint32_t func_idx;
  uint32_t pc;
  uint32_t locals_base;
  uint32_t locals_count;
};

struct capylang_str_desc {
  uint32_t offset;
  uint32_t len;
};

struct capylang_heap_obj {
  uint32_t offset;
  uint32_t len;
  uint32_t cap;
  uint32_t tag;
};

struct capylang_vm;

typedef int (*capylang_host_fn)(void *ctx, const char *mod, const char *sym,
                                const struct capylang_val *args, uint32_t argc,
                                struct capylang_val *out, char *err_buf,
                                size_t err_cap, struct capylang_vm *vm);

struct capylang_vm {
  const struct capylang_module *mod;
  capylang_host_fn host_fn;
  void *host_ctx;
  uint64_t fuel_limit;
  uint64_t fuel_remaining;
  uint64_t fuel_used;
  int last_error;
  uint32_t last_pc;
  char error_detail[128];

  uint32_t sp;
  struct capylang_val stack[CAPYLANG_STACK_CAP];

  uint32_t frame_count;
  struct capylang_frame frames[CAPYLANG_FRAMES_MAX];
  uint32_t locals_used;
  struct capylang_val locals_pool[CAPYLANG_LOCALS_POOL];

  uint32_t str_arena_used;
  uint32_t str_count;
  uint8_t str_arena[CAPYLANG_STR_ARENA_BYTES];
  struct capylang_str_desc strings[CAPYLANG_STR_MAX];

  uint32_t heap_obj_count;
  uint32_t heap_slots_used;
  struct capylang_heap_obj heap_objs[CAPYLANG_HEAP_OBJS_MAX];
  struct capylang_val heap_slots[CAPYLANG_HEAP_SLOTS_MAX];
};

#define CAPYLANG_HOST_MAX_FILES 32u
#define CAPYLANG_HOST_MAX_KV 32u

struct capylang_host_fs_entry {
  uint8_t used;
  char path[68];
  char body[256];
};

struct capylang_host_kv_entry {
  uint8_t used;
  char key[68];
  char val[128];
};

struct capylang_host_v1 {
  int live_mode;
  uint64_t draw_ops;
  int64_t next_win_handle;
  int active_win_handle;
  int64_t last_frame_checksum;
  uint64_t info_logs;
  struct capylang_host_fs_entry files[CAPYLANG_HOST_MAX_FILES];
  struct capylang_host_kv_entry kv[CAPYLANG_HOST_MAX_KV];
};

void capylang_blake3_128(const uint8_t *data, size_t len, uint8_t out[16]);
int capylang_module_parse(const uint8_t *bytes, size_t len,
                          struct capylang_module *out);
const char *capylang_err_code(int err);

void capylang_vm_init(struct capylang_vm *vm, const struct capylang_module *mod,
                      capylang_host_fn host_fn, void *host_ctx,
                      uint64_t fuel_limit);
int capylang_vm_run(struct capylang_vm *vm, const char *entry_name,
                    struct capylang_val *out_ret);

int capylang_vm_make_str(struct capylang_vm *vm, const char *s, size_t len,
                         struct capylang_val *out);
const char *capylang_vm_str_data(const struct capylang_vm *vm,
                                 const struct capylang_val *v,
                                 size_t *out_len);

void capylang_host_v1_init(struct capylang_host_v1 *host, int live_mode);
int capylang_host_v1_dispatch(void *ctx, const char *mod, const char *sym,
                              const struct capylang_val *args, uint32_t argc,
                              struct capylang_val *out, char *err_buf,
                              size_t err_cap, struct capylang_vm *vm);

#ifdef __cplusplus
}
#endif

#endif /* CAPYLANG_VM_H */
