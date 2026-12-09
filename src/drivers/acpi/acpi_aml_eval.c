#include "internal/acpi_aml_internal.h"

#define AML_POOL_SLOTS 24u

enum aml_flow {
  AML_FLOW_NONE = 0,
  AML_FLOW_RETURN = 1,
  AML_FLOW_BREAK = 2,
  AML_FLOW_CONTINUE = 3
};

struct aml_frame {
  int16_t scope;
  int8_t local_slot[8];
  int8_t arg_slot[7];
};

struct aml_eval_ctx {
  const struct acpi_aml_ns *ns;
  const struct acpi_aml_table_view *tables;
  uint8_t table_count;
  const struct acpi_aml_io *io;
  uint32_t steps;
  uint8_t call_depth;
  uint8_t in_use;
  uint8_t pool_used[AML_POOL_SLOTS];
  struct acpi_aml_value pool[AML_POOL_SLOTS];
};

static struct aml_eval_ctx g_aml_eval_ctx;

static int8_t pool_alloc(struct aml_eval_ctx *ctx) {
  for (uint8_t i = 0u; i < AML_POOL_SLOTS; ++i) {
    if (!ctx->pool_used[i]) {
      ctx->pool_used[i] = 1u;
      aml_zero_bytes(&ctx->pool[i], sizeof(ctx->pool[i]));
      return (int8_t)i;
    }
  }
  return -1;
}

static void frame_init(struct aml_frame *f, int16_t scope) {
  f->scope = scope;
  for (int i = 0; i < 8; ++i) f->local_slot[i] = -1;
  for (int i = 0; i < 7; ++i) f->arg_slot[i] = -1;
}

static void frame_release(struct aml_eval_ctx *ctx, struct aml_frame *f) {
  for (int i = 0; i < 8; ++i) {
    if (f->local_slot[i] >= 0) {
      ctx->pool_used[(uint8_t)f->local_slot[i]] = 0u;
      f->local_slot[i] = -1;
    }
  }
  for (int i = 0; i < 7; ++i) {
    if (f->arg_slot[i] >= 0) {
      ctx->pool_used[(uint8_t)f->arg_slot[i]] = 0u;
      f->arg_slot[i] = -1;
    }
  }
}

static int val_to_int(const struct acpi_aml_value *v, uint64_t *out) {
  if (!v || !out) return -1;
  if (v->type == ACPI_AML_VAL_INT) {
    *out = v->integer;
    return 0;
  }
  if (v->type == ACPI_AML_VAL_BUFFER) {
    uint64_t acc = 0u;
    uint16_t n = v->len < 8u ? v->len : 8u;
    for (uint16_t i = 0u; i < n; ++i) acc |= (uint64_t)v->buf[i] << (8u * i);
    *out = acc;
    return 0;
  }
  return -1;
}

static void scalar_from_value(struct acpi_aml_scalar *dst,
                              const struct acpi_aml_value *src) {
  aml_zero_bytes(dst, sizeof(*dst));
  dst->type = src->type;
  dst->integer = src->integer;
  if (src->type == ACPI_AML_VAL_STRING) {
    uint16_t n = src->len < ACPI_AML_MAX_SCALAR_STR - 1u
                     ? src->len
                     : ACPI_AML_MAX_SCALAR_STR - 1u;
    aml_copy_bytes(dst->str, src->str, n);
    dst->str[n] = '\0';
    dst->len = (uint8_t)n;
  } else if (src->type == ACPI_AML_VAL_BUFFER) {
    uint16_t n = src->len < ACPI_AML_MAX_SCALAR_STR
                     ? src->len
                     : ACPI_AML_MAX_SCALAR_STR;
    aml_copy_bytes(dst->str, src->buf, n);
    dst->len = (uint8_t)n;
  }
}

static void value_from_scalar(struct acpi_aml_value *dst,
                              const struct acpi_aml_scalar *src) {
  aml_zero_bytes(dst, sizeof(*dst));
  dst->type = src->type;
  dst->integer = src->integer;
  dst->len = src->len;
  if (src->type == ACPI_AML_VAL_STRING) {
    aml_copy_bytes(dst->str, src->str, src->len);
    dst->str[src->len] = '\0';
  } else if (src->type == ACPI_AML_VAL_BUFFER) {
    aml_copy_bytes(dst->buf, src->str, src->len);
  }
}

static int eval_node_internal(struct aml_eval_ctx *ctx, int16_t node_idx,
                              const uint64_t *args, uint8_t arg_count,
                              struct acpi_aml_value *out);

static int eval_term_arg(struct aml_eval_ctx *ctx, struct aml_frame *f,
                         const uint8_t *aml, uint32_t end, uint32_t *pos,
                         struct acpi_aml_value *out);

static int read_opregion_bytes(struct aml_eval_ctx *ctx,
                               const struct acpi_aml_node *reg,
                               uint32_t byte_off, uint8_t access_bytes,
                               uint8_t need, uint64_t *raw_out) {
  if (!ctx->io || !need || need > 8u) return -1;
  if ((uint64_t)byte_off + (uint64_t)need > reg->region_length) return -1;

  uint64_t raw = 0u;
  if (reg->space_id == ACPI_AML_SPACE_SYSTEM_IO) {
    uint64_t base = reg->region_offset + (uint64_t)byte_off;
    if (base > 0xFFFFu || base + need > 0x10000u) return -1;
    uint16_t port = (uint16_t)base;
    if (access_bytes == 4u && (byte_off % 4u) == 0u && need <= 4u &&
        ctx->io->io_read32) {
      raw = ctx->io->io_read32(ctx->io->io_ctx, port);
    } else if (access_bytes == 2u && (byte_off % 2u) == 0u && need <= 2u &&
               ctx->io->io_read16) {
      raw = ctx->io->io_read16(ctx->io->io_ctx, port);
    } else if (ctx->io->io_read8) {
      for (uint8_t i = 0u; i < need; ++i) {
        uint8_t b = ctx->io->io_read8(ctx->io->io_ctx, (uint16_t)(port + i));
        raw |= (uint64_t)b << (8u * i);
      }
    } else {
      return -1;
    }
    *raw_out = raw;
    return 0;
  }

  if (reg->space_id == ACPI_AML_SPACE_EMBEDDED_CONTROL) {
    if (!ctx->io->ec_read8) return -1;
    uint64_t base = reg->region_offset + (uint64_t)byte_off;
    if (base + need > 256u) return -1;
    for (uint8_t i = 0u; i < need; ++i) {
      uint8_t b = 0u;
      if (ctx->io->ec_read8(ctx->io->ec_ctx, (uint8_t)(base + i), &b) != 0) {
        return -1;
      }
      raw |= (uint64_t)b << (8u * i);
    }
    *raw_out = raw;
    return 0;
  }

  if (reg->space_id == ACPI_AML_SPACE_SYSTEM_MEM) {
    if (!ctx->io->map_mem) return -1;
    uint64_t base = reg->region_offset;
    if (base > UINT64_MAX - byte_off || base + byte_off > UINT64_MAX - need) {
      return -1;
    }
    const uint8_t *p = ctx->io->map_mem(ctx->io->mem_ctx, base + byte_off, need);
    if (!p) return -1;
    for (uint8_t i = 0u; i < need; ++i) raw |= (uint64_t)p[i] << (8u * i);
    *raw_out = raw;
    return 0;
  }

  return -1;
}

static int eval_field_read(struct aml_eval_ctx *ctx,
                           const struct acpi_aml_node *node,
                           struct acpi_aml_value *out) {
  if (node->ref_node < 0 || (uint16_t)node->ref_node >= ctx->ns->node_count) {
    return -1;
  }
  const struct acpi_aml_node *reg = &ctx->ns->nodes[node->ref_node];
  if (reg->kind != ACPI_AML_NODE_OPREGION) return -1;
  if (node->bit_width == 0u || node->bit_width > 64u) return -1;

  uint32_t byte_off = node->bit_offset / 8u;
  uint32_t bit_shift = node->bit_offset % 8u;
  uint32_t total_bits = bit_shift + (uint32_t)node->bit_width;
  if (total_bits > 64u) return -1;
  uint8_t need = (uint8_t)((total_bits + 7u) / 8u);

  uint64_t raw = 0u;
  if (read_opregion_bytes(ctx, reg, byte_off, node->access_bytes, need, &raw) != 0) {
    return -1;
  }
  uint64_t val = raw >> bit_shift;
  if (node->bit_width < 64u) {
    val &= (1ULL << node->bit_width) - 1ULL;
  }
  aml_zero_bytes(out, sizeof(*out));
  out->type = ACPI_AML_VAL_INT;
  out->integer = val;
  return 0;
}

static int eval_store_target(struct aml_eval_ctx *ctx, struct aml_frame *f,
                             const uint8_t *aml, uint32_t end, uint32_t *pos,
                             const struct acpi_aml_value *src) {
  if (*pos >= end) return -1;
  uint8_t op = aml[*pos];
  if (op == 0x00u) { *pos += 1u; return 0; } /* NullName */
  if (op == 0x5Bu && *pos + 1u < end && aml[*pos + 1u] == 0x31u) {
    *pos += 2u;
    return 0; /* DebugOp */
  }
  if (op >= 0x60u && op <= 0x67u) {
    uint8_t idx = (uint8_t)(op - 0x60u);
    *pos += 1u;
    if (f->local_slot[idx] < 0) f->local_slot[idx] = pool_alloc(ctx);
    if (f->local_slot[idx] < 0) return -1;
    ctx->pool[(uint8_t)f->local_slot[idx]] = *src;
    return 0;
  }
  if (op >= 0x68u && op <= 0x6Eu) {
    uint8_t idx = (uint8_t)(op - 0x68u);
    *pos += 1u;
    if (f->arg_slot[idx] < 0) f->arg_slot[idx] = pool_alloc(ctx);
    if (f->arg_slot[idx] < 0) return -1;
    ctx->pool[(uint8_t)f->arg_slot[idx]] = *src;
    return 0;
  }
  if (op == 0x88u) { /* IndexOp(TargetContainer, IndexValue, NullTarget) */
    *pos += 1u;
    if (*pos >= end) return -1;
    uint8_t cop = aml[*pos];
    int8_t slot = -1;
    if (cop >= 0x60u && cop <= 0x67u) {
      slot = f->local_slot[cop - 0x60u];
      *pos += 1u;
    } else if (cop >= 0x68u && cop <= 0x6Eu) {
      slot = f->arg_slot[cop - 0x68u];
      *pos += 1u;
    } else {
      return -1;
    }
    struct acpi_aml_value idx_val;
    uint64_t elem_idx = 0u;
    if (eval_term_arg(ctx, f, aml, end, pos, &idx_val) != 0 ||
        val_to_int(&idx_val, &elem_idx) != 0) {
      return -1;
    }
    /* IndexOp third operand is Target (usually NullName 0x00). */
    if (*pos >= end) return -1;
    if (aml[*pos] == 0x00u) { *pos += 1u; }
    else { return -1; }
    if (slot < 0) return -1;
    struct acpi_aml_value *container = &ctx->pool[(uint8_t)slot];
    if (container->type == ACPI_AML_VAL_PACKAGE) {
      if (elem_idx >= container->pkg_count) return -1;
      scalar_from_value(&container->pkg[elem_idx], src);
      return 0;
    }
    if (container->type == ACPI_AML_VAL_BUFFER) {
      uint64_t bv = 0u;
      if (elem_idx >= container->len || val_to_int(src, &bv) != 0) return -1;
      container->buf[elem_idx] = (uint8_t)(bv & 0xFFu);
      return 0;
    }
    return -1;
  }
  /* Reject hardware writes (Field / OpRegion / Name) in read-only 11B evaluator. */
  return -1;
}

static int eval_int_arg(struct aml_eval_ctx *ctx, struct aml_frame *f,
                        const uint8_t *aml, uint32_t end, uint32_t *pos,
                        uint64_t *out) {
  struct acpi_aml_value v;
  if (eval_term_arg(ctx, f, aml, end, pos, &v) != 0) return -1;
  return val_to_int(&v, out);
}

static int eval_binary_arith(struct aml_eval_ctx *ctx, struct aml_frame *f,
                             uint8_t op, const uint8_t *aml, uint32_t end,
                             uint32_t *pos, struct acpi_aml_value *out) {
  uint64_t a = 0u, b = 0u, res = 0u;
  if (eval_int_arg(ctx, f, aml, end, pos, &a) != 0 ||
      eval_int_arg(ctx, f, aml, end, pos, &b) != 0) {
    return -1;
  }
  switch (op) {
  case 0x72u: res = a + b; break;
  case 0x74u: res = a - b; break;
  case 0x77u: res = a * b; break;
  case 0x79u: res = b < 64u ? (a << b) : 0u; break;
  case 0x7Au: res = b < 64u ? (a >> b) : 0u; break;
  case 0x7Bu: res = a & b; break;
  case 0x7Cu: res = ~(a & b); break;
  case 0x7Du: res = a | b; break;
  case 0x7Eu: res = ~(a | b); break;
  case 0x7Fu: res = a ^ b; break;
  default: return -1;
  }
  aml_zero_bytes(out, sizeof(*out));
  out->type = ACPI_AML_VAL_INT;
  out->integer = res;
  return eval_store_target(ctx, f, aml, end, pos, out);
}

static int eval_term_arg(struct aml_eval_ctx *ctx, struct aml_frame *f,
                         const uint8_t *aml, uint32_t end, uint32_t *pos,
                         struct acpi_aml_value *out) {
  if (!ctx || !f || !aml || !pos || !out || *pos >= end) return -1;
  if (++ctx->steps > ACPI_AML_MAX_STEPS) return -1;

  aml_zero_bytes(out, sizeof(*out));
  uint64_t cval = 0u;
  if (aml_parse_const_int(aml, end, pos, &cval) == 0) {
    out->type = ACPI_AML_VAL_INT;
    out->integer = cval;
    return 0;
  }

  uint8_t op = aml[*pos];
  if (op == 0x0Du) { /* StringPrefix */
    uint32_t p = *pos + 1u;
    while (p < end && aml[p] != 0u) ++p;
    if (p >= end) return -1;
    uint32_t raw_len = p - (*pos + 1u);
    uint16_t n = raw_len < ACPI_AML_MAX_STR_BYTES - 1u
                     ? (uint16_t)raw_len
                     : (uint16_t)(ACPI_AML_MAX_STR_BYTES - 1u);
    out->type = ACPI_AML_VAL_STRING;
    out->len = n;
    aml_copy_bytes(out->str, aml + *pos + 1u, n);
    out->str[n] = '\0';
    *pos = p + 1u;
    return 0;
  }
  if (op == 0x11u) { /* BufferOp */
    *pos += 1u;
    uint32_t pkg_end = 0u;
    uint64_t buf_sz = 0u;
    if (aml_parse_pkg_length(aml, end, pos, &pkg_end) != 0) return -1;
    if (eval_int_arg(ctx, f, aml, pkg_end, pos, &buf_sz) != 0) return -1;
    if (buf_sz > ACPI_AML_MAX_BUF_BYTES) buf_sz = ACPI_AML_MAX_BUF_BYTES;
    uint32_t avail = pkg_end - *pos;
    uint16_t copy = (uint16_t)(avail < buf_sz ? avail : buf_sz);
    out->type = ACPI_AML_VAL_BUFFER;
    out->len = (uint16_t)buf_sz;
    aml_copy_bytes(out->buf, aml + *pos, copy);
    *pos = pkg_end;
    return 0;
  }
  if (op == 0x12u || op == 0x13u) { /* PackageOp / VarPackageOp */
    *pos += 1u;
    uint32_t pkg_end = 0u;
    uint64_t count = 0u;
    if (aml_parse_pkg_length(aml, end, pos, &pkg_end) != 0) return -1;
    if (op == 0x12u) {
      if (*pos >= pkg_end) return -1;
      count = aml[(*pos)++];
    } else {
      if (eval_int_arg(ctx, f, aml, pkg_end, pos, &count) != 0) return -1;
    }
    if (count > ACPI_AML_MAX_PKG_ELEMS) count = ACPI_AML_MAX_PKG_ELEMS;
    out->type = ACPI_AML_VAL_PACKAGE;
    out->pkg_count = (uint8_t)count;
    for (uint8_t i = 0u; i < out->pkg_count && *pos < pkg_end; ++i) {
      struct acpi_aml_value elem;
      if (eval_term_arg(ctx, f, aml, pkg_end, pos, &elem) != 0) return -1;
      scalar_from_value(&out->pkg[i], &elem);
    }
    *pos = pkg_end;
    return 0;
  }
  if (op >= 0x60u && op <= 0x67u) { /* Local0..7 */
    int8_t slot = f->local_slot[op - 0x60u];
    *pos += 1u;
    if (slot < 0) {
      out->type = ACPI_AML_VAL_INT;
      out->integer = 0u;
    } else {
      *out = ctx->pool[(uint8_t)slot];
    }
    return 0;
  }
  if (op >= 0x68u && op <= 0x6Eu) { /* Arg0..6 */
    int8_t slot = f->arg_slot[op - 0x68u];
    *pos += 1u;
    if (slot < 0) {
      out->type = ACPI_AML_VAL_INT;
      out->integer = 0u;
    } else {
      *out = ctx->pool[(uint8_t)slot];
    }
    return 0;
  }
  if (op == 0x70u) { /* StoreOp */
    *pos += 1u;
    if (eval_term_arg(ctx, f, aml, end, pos, out) != 0) return -1;
    return eval_store_target(ctx, f, aml, end, pos, out);
  }
  if (op == 0x72u || op == 0x74u || op == 0x77u || op == 0x79u ||
      op == 0x7Au || op == 0x7Bu || op == 0x7Cu || op == 0x7Du ||
      op == 0x7Eu || op == 0x7Fu) {
    *pos += 1u;
    return eval_binary_arith(ctx, f, op, aml, end, pos, out);
  }
  if (op == 0x78u) { /* DivideOp(Dividend, Divisor, RemainderTarget, QuotientTarget) */
    uint64_t a = 0u, b = 0u;
    *pos += 1u;
    if (eval_int_arg(ctx, f, aml, end, pos, &a) != 0 ||
        eval_int_arg(ctx, f, aml, end, pos, &b) != 0 || b == 0u) {
      return -1;
    }
    struct acpi_aml_value rem = {0};
    rem.type = ACPI_AML_VAL_INT;
    rem.integer = a % b;
    if (eval_store_target(ctx, f, aml, end, pos, &rem) != 0) return -1;
    out->type = ACPI_AML_VAL_INT;
    out->integer = a / b;
    return eval_store_target(ctx, f, aml, end, pos, out);
  }
  if (op == 0x75u || op == 0x76u) { /* Increment / Decrement */
    uint32_t save = *pos + 1u;
    uint32_t p2 = save;
    *pos = save;
    uint64_t v = 0u;
    if (eval_int_arg(ctx, f, aml, end, pos, &v) != 0) return -1;
    out->type = ACPI_AML_VAL_INT;
    out->integer = op == 0x75u ? v + 1u : v - 1u;
    return eval_store_target(ctx, f, aml, end, &p2, out);
  }
  if (op == 0x80u) { /* NotOp */
    uint64_t v = 0u;
    *pos += 1u;
    if (eval_int_arg(ctx, f, aml, end, pos, &v) != 0) return -1;
    out->type = ACPI_AML_VAL_INT;
    out->integer = ~v;
    return eval_store_target(ctx, f, aml, end, pos, out);
  }
  if (op == 0x87u) { /* SizeOfOp */
    struct acpi_aml_value v;
    *pos += 1u;
    if (eval_term_arg(ctx, f, aml, end, pos, &v) != 0) return -1;
    out->type = ACPI_AML_VAL_INT;
    out->integer = v.type == ACPI_AML_VAL_PACKAGE ? v.pkg_count : v.len;
    return 0;
  }
  if (op == 0x88u) { /* IndexOp(Container, Idx, Target) */
    struct acpi_aml_value cont;
    uint64_t idx = 0u;
    *pos += 1u;
    if (eval_term_arg(ctx, f, aml, end, pos, &cont) != 0 ||
        eval_int_arg(ctx, f, aml, end, pos, &idx) != 0) {
      return -1;
    }
    if (cont.type == ACPI_AML_VAL_PACKAGE && idx < cont.pkg_count) {
      value_from_scalar(out, &cont.pkg[idx]);
    } else if (cont.type == ACPI_AML_VAL_BUFFER && idx < cont.len) {
      out->type = ACPI_AML_VAL_INT;
      out->integer = cont.buf[idx];
    } else {
      return -1;
    }
    return eval_store_target(ctx, f, aml, end, pos, out);
  }
  if (op == 0x83u) { /* DerefOfOp */
    *pos += 1u;
    return eval_term_arg(ctx, f, aml, end, pos, out);
  }
  if (op == 0x99u) { /* ToIntegerOp(Operand, Target) */
    uint64_t v = 0u;
    *pos += 1u;
    if (eval_int_arg(ctx, f, aml, end, pos, &v) != 0) return -1;
    out->type = ACPI_AML_VAL_INT;
    out->integer = v;
    return eval_store_target(ctx, f, aml, end, pos, out);
  }
  if (op == 0x90u || op == 0x91u || op == 0x93u || op == 0x94u || op == 0x95u) {
    uint64_t a = 0u, b = 0u;
    *pos += 1u;
    if (eval_int_arg(ctx, f, aml, end, pos, &a) != 0 ||
        eval_int_arg(ctx, f, aml, end, pos, &b) != 0) {
      return -1;
    }
    out->type = ACPI_AML_VAL_INT;
    if (op == 0x90u) out->integer = (a && b) ? UINT64_MAX : 0u;
    else if (op == 0x91u) out->integer = (a || b) ? UINT64_MAX : 0u;
    else if (op == 0x93u) out->integer = (a == b) ? UINT64_MAX : 0u;
    else if (op == 0x94u) out->integer = (a > b) ? UINT64_MAX : 0u;
    else out->integer = (a < b) ? UINT64_MAX : 0u;
    return 0;
  }
  if (op == 0x92u) { /* LNotOp + two-byte LNotEqual/LLessEqual/LGreaterEqual */
    *pos += 1u;
    if (*pos < end &&
        (aml[*pos] == 0x93u || aml[*pos] == 0x94u || aml[*pos] == 0x95u)) {
      uint8_t sub = aml[(*pos)++];
      uint64_t a = 0u, b = 0u;
      if (eval_int_arg(ctx, f, aml, end, pos, &a) != 0 ||
          eval_int_arg(ctx, f, aml, end, pos, &b) != 0) {
        return -1;
      }
      out->type = ACPI_AML_VAL_INT;
      if (sub == 0x93u) out->integer = (a != b) ? UINT64_MAX : 0u;
      else if (sub == 0x94u) out->integer = (a <= b) ? UINT64_MAX : 0u;
      else out->integer = (a >= b) ? UINT64_MAX : 0u;
      return 0;
    }
    uint64_t a = 0u;
    if (eval_int_arg(ctx, f, aml, end, pos, &a) != 0) return -1;
    out->type = ACPI_AML_VAL_INT;
    out->integer = a == 0u ? UINT64_MAX : 0u;
    return 0;
  }
  if (op == 0x5Bu) {
    if (*pos + 1u >= end) return -1;
    uint8_t sub = aml[*pos + 1u];
    *pos += 2u;
    if (sub == 0x12u) { /* CondRefOf(Name, Target) */
      struct aml_parsed_name nm;
      if (aml_parse_name_string(aml, end, pos, &nm) != 0) return -1;
      int16_t hit = aml_resolve_parsed_name(ctx->ns, f->scope, &nm, 1);
      struct acpi_aml_value dummy = {0};
      (void)eval_store_target(ctx, f, aml, end, pos, &dummy);
      out->type = ACPI_AML_VAL_INT;
      out->integer = hit >= 0 ? UINT64_MAX : 0u;
      return 0;
    }
    if (sub == 0x23u) { /* Acquire(Mutex, Timeout) -> always 0 (acquired) */
      struct aml_parsed_name nm;
      if (aml_parse_name_string(aml, end, pos, &nm) != 0 || *pos + 2u > end) {
        return -1;
      }
      *pos += 2u;
      out->type = ACPI_AML_VAL_INT;
      out->integer = 0u;
      return 0;
    }
    return -1;
  }

  /* NameString reference / Method invocation */
  struct aml_parsed_name nm;
  if (aml_parse_name_string(aml, end, pos, &nm) != 0) return -1;
  int16_t target = aml_resolve_parsed_name(ctx->ns, f->scope, &nm, 1);
  if (target < 0) return -1;
  const struct acpi_aml_node *tn = &ctx->ns->nodes[target];
  if (tn->kind == ACPI_AML_NODE_METHOD) {
    uint64_t call_args[7] = {0};
    for (uint8_t a = 0u; a < tn->arg_count; ++a) {
      if (eval_int_arg(ctx, f, aml, end, pos, &call_args[a]) != 0) return -1;
    }
    return eval_node_internal(ctx, target, call_args, tn->arg_count, out);
  }
  return eval_node_internal(ctx, target, NULL, 0u, out);
}

static int eval_block(struct aml_eval_ctx *ctx, struct aml_frame *f,
                      const uint8_t *aml, uint32_t start, uint32_t end,
                      enum aml_flow *flow, struct acpi_aml_value *ret_val) {
  uint32_t pos = start;
  while (pos < end && *flow == AML_FLOW_NONE) {
    if (++ctx->steps > ACPI_AML_MAX_STEPS) return -1;
    uint8_t op = aml[pos];
    if (op == 0xA3u) { ++pos; continue; } /* Noop */
    if (op == 0xA5u) { ++pos; *flow = AML_FLOW_BREAK; return 0; }
    if (op == 0xCCu) { ++pos; *flow = AML_FLOW_CONTINUE; return 0; }
    if (op == 0xA4u) { /* ReturnOp */
      ++pos;
      if (eval_term_arg(ctx, f, aml, end, &pos, ret_val) != 0) return -1;
      *flow = AML_FLOW_RETURN;
      return 0;
    }
    if (op == 0xA0u) { /* IfOp */
      ++pos;
      uint32_t pkg_end = 0u;
      uint64_t pred = 0u;
      if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return -1;
      if (eval_int_arg(ctx, f, aml, pkg_end, &pos, &pred) != 0) return -1;
      if (pred != 0u) {
        if (eval_block(ctx, f, aml, pos, pkg_end, flow, ret_val) != 0) return -1;
      }
      pos = pkg_end;
      if (pos < end && aml[pos] == 0xA1u) { /* ElseOp */
        ++pos;
        uint32_t else_end = 0u;
        if (aml_parse_pkg_length(aml, end, &pos, &else_end) != 0) return -1;
        if (pred == 0u && *flow == AML_FLOW_NONE) {
          if (eval_block(ctx, f, aml, pos, else_end, flow, ret_val) != 0) return -1;
        }
        pos = else_end;
      }
      continue;
    }
    if (op == 0xA2u) { /* WhileOp */
      ++pos;
      uint32_t pkg_end = 0u;
      if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return -1;
      uint32_t pred_pos = pos;
      for (;;) {
        if (++ctx->steps > ACPI_AML_MAX_STEPS) return -1;
        uint32_t cur = pred_pos;
        uint64_t pred = 0u;
        if (eval_int_arg(ctx, f, aml, pkg_end, &cur, &pred) != 0) return -1;
        if (pred == 0u) break;
        enum aml_flow loop_flow = AML_FLOW_NONE;
        if (eval_block(ctx, f, aml, cur, pkg_end, &loop_flow, ret_val) != 0) {
          return -1;
        }
        if (loop_flow == AML_FLOW_RETURN) {
          *flow = AML_FLOW_RETURN;
          return 0;
        }
        if (loop_flow == AML_FLOW_BREAK) break;
      }
      pos = pkg_end;
      continue;
    }
    if (op == 0x86u) { /* Notify(Object, Value) - read-only no-op */
      ++pos;
      struct aml_parsed_name nm;
      uint64_t val = 0u;
      if (aml_parse_name_string(aml, end, &pos, &nm) != 0 ||
          eval_int_arg(ctx, f, aml, end, &pos, &val) != 0) {
        return -1;
      }
      continue;
    }
    if (op == 0x5Bu && pos + 1u < end) {
      uint8_t sub = aml[pos + 1u];
      if (sub == 0x27u) { /* Release(Mutex) */
        struct aml_parsed_name nm;
        pos += 2u;
        if (aml_parse_name_string(aml, end, &pos, &nm) != 0) return -1;
        continue;
      }
      if (sub == 0x21u || sub == 0x22u) { /* Stall / Sleep - bounded no-op */
        uint64_t d = 0u;
        pos += 2u;
        if (eval_int_arg(ctx, f, aml, end, &pos, &d) != 0) return -1;
        continue;
      }
    }
    struct acpi_aml_value discard;
    if (eval_term_arg(ctx, f, aml, end, &pos, &discard) != 0) return -1;
  }
  return 0;
}

static int eval_node_internal(struct aml_eval_ctx *ctx, int16_t node_idx,
                              const uint64_t *args, uint8_t arg_count,
                              struct acpi_aml_value *out) {
  if (!ctx || !out || node_idx < 0 || (uint16_t)node_idx >= ctx->ns->node_count) {
    return -1;
  }
  if (ctx->call_depth >= ACPI_AML_MAX_CALL_DEPTH) return -1;

  for (int hops = 0; hops < 8; ++hops) {
    const struct acpi_aml_node *n = &ctx->ns->nodes[node_idx];
    if (n->kind != ACPI_AML_NODE_ALIAS) break;
    if (n->ref_node < 0) return -1;
    node_idx = n->ref_node;
  }
  const struct acpi_aml_node *node = &ctx->ns->nodes[node_idx];
  if (node->kind == ACPI_AML_NODE_ALIAS) return -1;
  if (node->kind == ACPI_AML_NODE_FIELD) {
    return eval_field_read(ctx, node, out);
  }
  if (node->table_idx >= ctx->table_count) return -1;
  const struct acpi_aml_table_view *tv = &ctx->tables[node->table_idx];
  if (!tv->data || node->body_offset > tv->length ||
      node->body_length > tv->length - node->body_offset) {
    return -1;
  }

  ctx->call_depth++;
  struct aml_frame frame;
  frame_init(&frame, node->kind == ACPI_AML_NODE_METHOD ? node_idx : node->parent);
  for (uint8_t i = 0u; i < arg_count && i < 7u; ++i) {
    int8_t slot = pool_alloc(ctx);
    if (slot < 0) {
      frame_release(ctx, &frame);
      ctx->call_depth--;
      return -1;
    }
    ctx->pool[(uint8_t)slot].type = ACPI_AML_VAL_INT;
    ctx->pool[(uint8_t)slot].integer = args ? args[i] : 0u;
    frame.arg_slot[i] = slot;
  }

  int rc = -1;
  uint32_t start = node->body_offset;
  uint32_t end = node->body_offset + node->body_length;
  if (node->kind == ACPI_AML_NODE_NAME) {
    uint32_t pos = start;
    rc = eval_term_arg(ctx, &frame, tv->data, end, &pos, out);
  } else if (node->kind == ACPI_AML_NODE_METHOD) {
    enum aml_flow flow = AML_FLOW_NONE;
    aml_zero_bytes(out, sizeof(*out));
    rc = eval_block(ctx, &frame, tv->data, start, end, &flow, out);
    if (rc == 0 && flow != AML_FLOW_RETURN && out->type == ACPI_AML_VAL_NONE) {
      out->type = ACPI_AML_VAL_INT;
      out->integer = 0u;
    }
  }

  frame_release(ctx, &frame);
  ctx->call_depth--;
  return rc;
}

int acpi_aml_eval_node(const struct acpi_aml_ns *ns,
                       const struct acpi_aml_table_view *tables,
                       uint8_t table_count, const struct acpi_aml_io *io,
                       int16_t node_idx, const uint64_t *args,
                       uint8_t arg_count, struct acpi_aml_value *out) {
  if (!ns || !tables || !table_count || !out || g_aml_eval_ctx.in_use) {
    return -1;
  }
  aml_zero_bytes(&g_aml_eval_ctx, sizeof(g_aml_eval_ctx));
  g_aml_eval_ctx.in_use = 1u;
  g_aml_eval_ctx.ns = ns;
  g_aml_eval_ctx.tables = tables;
  g_aml_eval_ctx.table_count = table_count;
  g_aml_eval_ctx.io = io;

  int rc = eval_node_internal(&g_aml_eval_ctx, node_idx, args, arg_count, out);
  g_aml_eval_ctx.in_use = 0u;
  return rc;
}
