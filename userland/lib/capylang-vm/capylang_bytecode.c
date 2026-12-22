#include "capylang/capylang_vm.h"

#include <stddef.h>
#include <stdint.h>

#define CAPY_SEC_CONSTS 0x01u
#define CAPY_SEC_FUNCTIONS 0x02u
#define CAPY_SEC_IMPORTS 0x03u
#define CAPY_SEC_DEBUG 0x04u

#define CAPY_CONST_INT 0x01u
#define CAPY_CONST_FLOAT 0x02u
#define CAPY_CONST_STR 0x03u

struct bc_cursor {
  const uint8_t *p;
  size_t len;
  size_t pos;
};

static uint16_t rd_u16_raw(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32_raw(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64_raw(const uint8_t *p) {
  uint64_t lo = (uint64_t)rd_u32_raw(p);
  uint64_t hi = (uint64_t)rd_u32_raw(p + 4u);
  return lo | (hi << 32);
}

static int cur_read_u8(struct bc_cursor *c, uint8_t *out) {
  if (c->pos >= c->len) return -1;
  *out = c->p[c->pos++];
  return 0;
}

static int cur_read_u32(struct bc_cursor *c, uint32_t *out) {
  if (c->pos + 4u > c->len) return -1;
  *out = rd_u32_raw(c->p + c->pos);
  c->pos += 4u;
  return 0;
}

static int cur_read_u64(struct bc_cursor *c, uint64_t *out) {
  if (c->pos + 8u > c->len) return -1;
  *out = rd_u64_raw(c->p + c->pos);
  c->pos += 8u;
  return 0;
}

static int cur_read_bytes(struct bc_cursor *c, uint32_t n, const uint8_t **out) {
  if ((size_t)n > c->len - c->pos) return -1;
  *out = c->p + c->pos;
  c->pos += (size_t)n;
  return 0;
}

static int cur_read_cstr(struct bc_cursor *c, char *dst, size_t cap) {
  uint32_t n = 0u;
  const uint8_t *bytes = NULL;
  size_t i;
  if (cur_read_u32(c, &n) != 0) return -1;
  if (cur_read_bytes(c, n, &bytes) != 0) return -1;
  if ((size_t)n >= cap) return -1;
  for (i = 0u; i < (size_t)n; ++i) dst[i] = (char)bytes[i];
  dst[n] = '\0';
  return 0;
}

static int parse_consts(const uint8_t *payload, uint32_t len,
                        struct capylang_module *out) {
  struct bc_cursor c = {payload, (size_t)len, 0u};
  uint32_t count = 0u, i;
  if (cur_read_u32(&c, &count) != 0) return -1;
  if (count > CAPYLANG_MAX_CONSTS) return -1;
  for (i = 0u; i < count; ++i) {
    uint8_t tag = 0u;
    struct capylang_const_entry *e = &out->consts[i];
    if (cur_read_u8(&c, &tag) != 0) return -1;
    if (tag == CAPY_CONST_INT) {
      uint64_t bits = 0u;
      if (cur_read_u64(&c, &bits) != 0) return -1;
      e->kind = CAPYLANG_VAL_INT;
      e->int_val = (int64_t)bits;
    } else if (tag == CAPY_CONST_FLOAT) {
      uint64_t bits = 0u;
      union {
        uint64_t u;
        double f;
      } conv;
      if (cur_read_u64(&c, &bits) != 0) return -1;
      conv.u = bits;
      e->kind = CAPYLANG_VAL_FLOAT;
      e->float_val = conv.f;
    } else if (tag == CAPY_CONST_STR) {
      uint32_t slen = 0u;
      const uint8_t *sp = NULL;
      if (cur_read_u32(&c, &slen) != 0) return -1;
      if (cur_read_bytes(&c, slen, &sp) != 0) return -1;
      e->kind = CAPYLANG_VAL_STR;
      e->str_ptr = sp;
      e->str_len = slen;
    } else {
      return -1;
    }
  }
  if (c.pos != c.len) return -1;
  out->const_count = count;
  return 0;
}

static int parse_functions(const uint8_t *payload, uint32_t len,
                           struct capylang_module *out) {
  struct bc_cursor c = {payload, (size_t)len, 0u};
  uint32_t count = 0u, i;
  if (cur_read_u32(&c, &count) != 0) return -1;
  if (count > CAPYLANG_MAX_FUNCS) return -1;
  for (i = 0u; i < count; ++i) {
    struct capylang_func_entry *f = &out->funcs[i];
    if (cur_read_cstr(&c, f->name, sizeof(f->name)) != 0) return -1;
    if (cur_read_u32(&c, &f->locals_count) != 0) return -1;
    if (cur_read_u32(&c, &f->code_len) != 0) return -1;
    if (cur_read_bytes(&c, f->code_len, &f->code) != 0) return -1;
  }
  if (c.pos != c.len) return -1;
  out->func_count = count;
  return 0;
}

static int parse_imports(const uint8_t *payload, uint32_t len,
                         struct capylang_module *out) {
  struct bc_cursor c = {payload, (size_t)len, 0u};
  uint32_t count = 0u, i;
  if (cur_read_u32(&c, &count) != 0) return -1;
  if (count > CAPYLANG_MAX_IMPORTS) return -1;
  for (i = 0u; i < count; ++i) {
    struct capylang_import_entry *imp = &out->imports[i];
    if (cur_read_cstr(&c, imp->module, sizeof(imp->module)) != 0) return -1;
    if (cur_read_cstr(&c, imp->symbol, sizeof(imp->symbol)) != 0) return -1;
  }
  if (c.pos != c.len) return -1;
  out->import_count = count;
  return 0;
}

int capylang_module_parse(const uint8_t *bytes, size_t len,
                          struct capylang_module *out) {
  uint8_t computed[16];
  uint32_t flags;
  size_t off, i;
  uint8_t *zero;

  if (!bytes || !out || len < CAPYLANG_HEADER_SIZE) {
    return CAPYLANG_ERR_MALFORMED_MODULE;
  }
  zero = (uint8_t *)out;
  for (i = 0u; i < sizeof(*out); ++i) zero[i] = 0u;

  if (bytes[0] != 'C' || bytes[1] != 'A' || bytes[2] != 'P' ||
      bytes[3] != 'Y') {
    return CAPYLANG_ERR_MALFORMED_MODULE;
  }
  out->bc_version = rd_u16_raw(bytes + 4u);
  out->abi_version = rd_u16_raw(bytes + 6u);
  flags = rd_u32_raw(bytes + 8u);
  out->body_length = rd_u32_raw(bytes + 12u);
  if (out->bc_version > 0u || out->abi_version > 1u || flags != 0u) {
    return CAPYLANG_ERR_MALFORMED_MODULE;
  }
  if ((size_t)out->body_length != len - CAPYLANG_HEADER_SIZE) {
    return CAPYLANG_ERR_MALFORMED_MODULE;
  }
  capylang_blake3_128(bytes + CAPYLANG_HEADER_SIZE, out->body_length, computed);
  for (i = 0u; i < 16u; ++i) {
    out->checksum[i] = bytes[16u + i];
    if (computed[i] != out->checksum[i]) return CAPYLANG_ERR_MALFORMED_MODULE;
  }

  off = CAPYLANG_HEADER_SIZE;
  while (off < len) {
    uint8_t tag;
    uint32_t slen;
    const uint8_t *payload;
    if (len - off < 5u) return CAPYLANG_ERR_MALFORMED_MODULE;
    tag = bytes[off];
    slen = rd_u32_raw(bytes + off + 1u);
    off += 5u;
    if ((size_t)slen > len - off) return CAPYLANG_ERR_MALFORMED_MODULE;
    payload = bytes + off;
    off += (size_t)slen;
    if (tag == CAPY_SEC_CONSTS) {
      if (parse_consts(payload, slen, out) != 0) {
        return CAPYLANG_ERR_MALFORMED_MODULE;
      }
    } else if (tag == CAPY_SEC_FUNCTIONS) {
      if (parse_functions(payload, slen, out) != 0) {
        return CAPYLANG_ERR_MALFORMED_MODULE;
      }
    } else if (tag == CAPY_SEC_IMPORTS) {
      if (parse_imports(payload, slen, out) != 0) {
        return CAPYLANG_ERR_MALFORMED_MODULE;
      }
    } else if (tag == CAPY_SEC_DEBUG) {
      /* Debug section optional in v0. */
    } else {
      return CAPYLANG_ERR_MALFORMED_MODULE;
    }
  }
  return CAPYLANG_OK;
}
