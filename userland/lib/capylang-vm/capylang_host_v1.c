#include "capylang/capylang_vm.h"
#include "internal/capylang_vm_internal.h"

#ifdef CAPYLANG_HOST_RING3_LIVE
#include "capyos/audio.h"
#include "capyos/display.h"
#include "capyos/sys.h"
#endif

static void copy_cstr(char *dst, size_t cap, const char *src, size_t len) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (src) {
    while (i < len && i + 1u < cap && src[i]) {
      dst[i] = src[i];
      i++;
    }
  }
  dst[i] = '\0';
}

static size_t cstr_len(const char *s) {
  size_t n = 0u;
  while (s && s[n]) n++;
  return n;
}

static int validate_sandbox_path(const char *path, size_t len) {
  size_t i;
  if (!path || len == 0u || len > 64u) return -1;
  if (path[0] == '/') return -1;
  for (i = 0u; i < len; ++i) {
    if (path[i] == '\\') return -1;
    if (path[i] == '.' && i + 1u < len && path[i + 1u] == '.') return -1;
  }
  return 0;
}

static struct capylang_val val_none_host(void) {
  struct capylang_val v;
  v.kind = CAPYLANG_VAL_NONE;
  v.bool_val = 0u;
  v.tag = 0u;
  v.int_val = 0;
  v.float_val = 0.0;
  v.handle = 0u;
  return v;
}

static struct capylang_val val_int(int64_t x) {
  struct capylang_val v = val_none_host();
  v.kind = CAPYLANG_VAL_INT;
  v.int_val = x;
  return v;
}

static struct capylang_val val_bool(int b) {
  struct capylang_val v = val_none_host();
  v.kind = CAPYLANG_VAL_BOOL;
  v.bool_val = (uint8_t)(b ? 1u : 0u);
  return v;
}

void capylang_host_v1_init(struct capylang_host_v1 *host, int live_mode) {
  size_t i;
  uint8_t *p = (uint8_t *)host;
  if (!host) return;
  for (i = 0u; i < sizeof(*host); ++i) p[i] = 0u;
  host->live_mode = live_mode;
  host->next_win_handle = 1;
}

int capylang_host_v1_dispatch(void *ctx, const char *mod, const char *sym,
                              const struct capylang_val *args, uint32_t argc,
                              struct capylang_val *out, char *err_buf,
                              size_t err_cap, struct capylang_vm *vm) {
  struct capylang_host_v1 *h = (struct capylang_host_v1 *)ctx;
  if (!h || !mod || !sym || !out) return CAPYLANG_ERR_HOST_CALL_FAILED;
  *out = val_none_host();

  if (capylang_str_eq(mod, "gfx2d")) {
    if (capylang_str_eq(sym, "open")) {
      if (argc != 3u) {
        copy_cstr(err_buf, err_cap, "H0001: gfx2d::open arity", 32u);
        return CAPYLANG_ERR_HOST_CALL_FAILED;
      }
      h->draw_ops++;
      *out = val_int(h->next_win_handle++);
      return CAPYLANG_OK;
    }
    if (capylang_str_eq(sym, "clear") || capylang_str_eq(sym, "rect") ||
        capylang_str_eq(sym, "rounded_rect") ||
        capylang_str_eq(sym, "glass_panel") ||
        capylang_str_eq(sym, "shadow") || capylang_str_eq(sym, "text") ||
        capylang_str_eq(sym, "present") || capylang_str_eq(sym, "close")) {
      h->draw_ops++;
      return CAPYLANG_OK;
    }
    return CAPYLANG_ERR_UNRESOLVED_IMPORT;
  }

  if (capylang_str_eq(mod, "input") && capylang_str_eq(sym, "replay_step")) {
    int64_t frame, rem, act = 0;
    if (argc < 1u || args[0].kind != CAPYLANG_VAL_INT) {
      copy_cstr(err_buf, err_cap, "H0001: replay_step expects frame Int", 40u);
      return CAPYLANG_ERR_HOST_CALL_FAILED;
    }
    frame = args[0].int_val;
    rem = frame % 9;
    if (rem == 0) act = 1;
    else if (rem == 2) act = 2;
    else if (rem == 4) act = 3;
    else if (rem == 6) act = 4;
    *out = val_int(act);
    return CAPYLANG_OK;
  }

  if (capylang_str_eq(mod, "audio") && capylang_str_eq(sym, "tone")) {
#ifdef CAPYLANG_HOST_RING3_LIVE
    if (h->live_mode && argc >= 3u && args[0].kind == CAPYLANG_VAL_INT &&
        args[1].kind == CAPYLANG_VAL_INT && args[2].kind == CAPYLANG_VAL_INT) {
      (void)capy_audio_tone((uint32_t)args[0].int_val,
                            (uint32_t)args[1].int_val,
                            (uint32_t)args[2].int_val * 256u, 11u);
    }
#endif
    return CAPYLANG_OK;
  }

  if (capylang_str_eq(mod, "metrics")) {
    if (capylang_str_eq(sym, "frame_begin")) return CAPYLANG_OK;
    if (capylang_str_eq(sym, "frame_end")) {
      if (argc >= 1u && args[0].kind == CAPYLANG_VAL_INT) {
        h->last_frame_checksum = args[0].int_val;
      }
      return CAPYLANG_OK;
    }
    return CAPYLANG_ERR_UNRESOLVED_IMPORT;
  }

  if (capylang_str_eq(mod, "fs")) {
    if (capylang_str_eq(sym, "write_text")) {
      size_t plen = 0u, blen = 0u, i;
      const char *p, *b;
      if (argc < 2u || args[0].kind != CAPYLANG_VAL_STR ||
          args[1].kind != CAPYLANG_VAL_STR) {
        copy_cstr(err_buf, err_cap, "H0001: fs::write_text bad args", 36u);
        return CAPYLANG_ERR_HOST_CALL_FAILED;
      }
      p = capylang_vm_str_data(vm, &args[0], &plen);
      b = capylang_vm_str_data(vm, &args[1], &blen);
      if (validate_sandbox_path(p, plen) != 0) {
        copy_cstr(err_buf, err_cap, "H0001: sandbox path denied", 32u);
        return CAPYLANG_ERR_HOST_CALL_FAILED;
      }
      for (i = 0u; i < CAPYLANG_HOST_MAX_FILES; ++i) {
        if (h->files[i].used && capylang_str_eq(h->files[i].path, p)) {
          copy_cstr(h->files[i].body, sizeof(h->files[i].body), b, blen);
          *out = val_bool(1);
          return CAPYLANG_OK;
        }
      }
      for (i = 0u; i < CAPYLANG_HOST_MAX_FILES; ++i) {
        if (!h->files[i].used) {
          h->files[i].used = 1u;
          copy_cstr(h->files[i].path, sizeof(h->files[i].path), p, plen);
          copy_cstr(h->files[i].body, sizeof(h->files[i].body), b, blen);
          *out = val_bool(1);
          return CAPYLANG_OK;
        }
      }
      *out = val_bool(0);
      return CAPYLANG_OK;
    }
    if (capylang_str_eq(sym, "read_text")) {
      size_t plen = 0u, i;
      const char *p;
      if (argc < 1u || args[0].kind != CAPYLANG_VAL_STR) {
        copy_cstr(err_buf, err_cap, "H0001: fs::read_text bad args", 36u);
        return CAPYLANG_ERR_HOST_CALL_FAILED;
      }
      p = capylang_vm_str_data(vm, &args[0], &plen);
      if (validate_sandbox_path(p, plen) != 0) {
        copy_cstr(err_buf, err_cap, "H0001: sandbox path denied", 32u);
        return CAPYLANG_ERR_HOST_CALL_FAILED;
      }
      for (i = 0u; i < CAPYLANG_HOST_MAX_FILES; ++i) {
        if (h->files[i].used && capylang_str_eq(h->files[i].path, p)) {
          (void)capylang_vm_make_str(vm, h->files[i].body,
                                     cstr_len(h->files[i].body), out);
          return CAPYLANG_OK;
        }
      }
      (void)capylang_vm_make_str(vm, "", 0u, out);
      return CAPYLANG_OK;
    }
    return CAPYLANG_ERR_UNRESOLVED_IMPORT;
  }

  if (capylang_str_eq(mod, "config")) {
    if (capylang_str_eq(sym, "set")) {
      size_t klen = 0u, vlen = 0u, i;
      const char *k, *v;
      if (argc < 2u || args[0].kind != CAPYLANG_VAL_STR ||
          args[1].kind != CAPYLANG_VAL_STR) {
        copy_cstr(err_buf, err_cap, "H0001: config::set bad args", 32u);
        return CAPYLANG_ERR_HOST_CALL_FAILED;
      }
      k = capylang_vm_str_data(vm, &args[0], &klen);
      v = capylang_vm_str_data(vm, &args[1], &vlen);
      for (i = 0u; i < CAPYLANG_HOST_MAX_KV; ++i) {
        if (h->kv[i].used && capylang_str_eq(h->kv[i].key, k)) {
          copy_cstr(h->kv[i].val, sizeof(h->kv[i].val), v, vlen);
          return CAPYLANG_OK;
        }
      }
      for (i = 0u; i < CAPYLANG_HOST_MAX_KV; ++i) {
        if (!h->kv[i].used) {
          h->kv[i].used = 1u;
          copy_cstr(h->kv[i].key, sizeof(h->kv[i].key), k, klen);
          copy_cstr(h->kv[i].val, sizeof(h->kv[i].val), v, vlen);
          return CAPYLANG_OK;
        }
      }
      return CAPYLANG_OK;
    }
    if (capylang_str_eq(sym, "get")) {
      size_t klen = 0u, i;
      const char *k;
      if (argc < 1u || args[0].kind != CAPYLANG_VAL_STR) {
        copy_cstr(err_buf, err_cap, "H0001: config::get bad args", 32u);
        return CAPYLANG_ERR_HOST_CALL_FAILED;
      }
      k = capylang_vm_str_data(vm, &args[0], &klen);
      for (i = 0u; i < CAPYLANG_HOST_MAX_KV; ++i) {
        if (h->kv[i].used && capylang_str_eq(h->kv[i].key, k)) {
          (void)capylang_vm_make_str(vm, h->kv[i].val,
                                     cstr_len(h->kv[i].val), out);
          return CAPYLANG_OK;
        }
      }
      (void)capylang_vm_make_str(vm, "", 0u, out);
      return CAPYLANG_OK;
    }
    return CAPYLANG_ERR_UNRESOLVED_IMPORT;
  }

  if (capylang_str_eq(mod, "time") && capylang_str_eq(sym, "now_us")) {
#ifdef CAPYLANG_HOST_RING3_LIVE
    if (h->live_mode) {
      *out = val_int((int64_t)capy_clock_monotonic_us());
      return CAPYLANG_OK;
    }
#endif
    *out = val_int(1000);
    return CAPYLANG_OK;
  }

  if (capylang_str_eq(mod, "log") && capylang_str_eq(sym, "info")) {
    h->info_logs++;
    return CAPYLANG_OK;
  }

  return CAPYLANG_ERR_UNRESOLVED_IMPORT;
}
