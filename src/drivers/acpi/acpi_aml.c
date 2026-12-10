#include "internal/acpi_aml_internal.h"

void aml_zero_bytes(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0; i < n; ++i) p[i] = 0u;
}

void aml_copy_bytes(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

int aml_name_eq(const char a[4], const char b[4]) {
  return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

static int is_lead_name_char(uint8_t c) {
  return (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_name_char(uint8_t c) {
  return is_lead_name_char(c) || (c >= '0' && c <= '9');
}

static int parse_name_seg(const uint8_t *aml, uint32_t end, uint32_t *pos,
                          char out[4]) {
  if (*pos + 4u > end) return -1;
  if (!is_lead_name_char(aml[*pos])) return -1;
  for (uint32_t i = 1u; i < 4u; ++i) {
    if (!is_name_char(aml[*pos + i])) return -1;
  }
  for (uint32_t i = 0u; i < 4u; ++i) out[i] = (char)aml[*pos + i];
  *pos += 4u;
  return 0;
}

int aml_parse_pkg_length(const uint8_t *aml, uint32_t end, uint32_t *pos,
                         uint32_t *out_pkg_end) {
  if (!aml || !pos || !out_pkg_end || *pos >= end) return -1;
  uint32_t start = *pos;
  uint8_t lead = aml[start];
  uint8_t follow = (uint8_t)((lead >> 6) & 0x03u);
  uint32_t hdr = 1u + (uint32_t)follow;
  if (start + hdr > end) return -1;

  uint32_t pkg_len = 0u;
  if (follow == 0u) {
    pkg_len = (uint32_t)(lead & 0x3Fu);
  } else {
    if ((lead & 0x30u) != 0u) return -1; /* ACPI §20.2.4 reserved bits */
    pkg_len = (uint32_t)(lead & 0x0Fu);
    for (uint8_t i = 0u; i < follow; ++i) {
      pkg_len |= (uint32_t)aml[start + 1u + i] << (4u + 8u * (uint32_t)i);
    }
  }
  if (pkg_len < hdr || pkg_len > end - start) return -1;
  *pos = start + hdr;
  *out_pkg_end = start + pkg_len;
  return 0;
}

int aml_parse_name_string(const uint8_t *aml, uint32_t end, uint32_t *pos,
                          struct aml_parsed_name *out) {
  if (!aml || !pos || !out || *pos >= end) return -1;
  aml_zero_bytes(out, sizeof(*out));
  uint32_t p = *pos;

  if (aml[p] == 0x5Cu) { /* '\' RootChar */
    out->from_root = 1u;
    ++p;
  } else {
    while (p < end && aml[p] == 0x5Eu) { /* '^' ParentPrefixChar */
      if (out->parent_ups >= ACPI_AML_MAX_SCOPE_DEPTH) return -1;
      out->parent_ups++;
      ++p;
    }
  }

  if (p >= end) return -1;
  if (aml[p] == 0x00u) { /* NullName */
    ++p;
    *pos = p;
    return 0;
  }
  if (aml[p] == 0x2Eu) { /* DualNamePrefix */
    ++p;
    if (parse_name_seg(aml, end, &p, out->segs[0]) != 0 ||
        parse_name_seg(aml, end, &p, out->segs[1]) != 0) {
      return -1;
    }
    out->seg_count = 2u;
    *pos = p;
    return 0;
  }
  if (aml[p] == 0x2Fu) { /* MultiNamePrefix */
    ++p;
    if (p >= end) return -1;
    uint8_t count = aml[p++];
    if (count == 0u || count > AML_NAME_SEG_MAX) return -1;
    for (uint8_t i = 0u; i < count; ++i) {
      if (parse_name_seg(aml, end, &p, out->segs[i]) != 0) return -1;
    }
    out->seg_count = count;
    *pos = p;
    return 0;
  }

  if (parse_name_seg(aml, end, &p, out->segs[0]) != 0) return -1;
  out->seg_count = 1u;
  *pos = p;
  return 0;
}

int aml_parse_const_int(const uint8_t *aml, uint32_t end, uint32_t *pos,
                        uint64_t *out) {
  if (!aml || !pos || !out || *pos >= end) return -1;
  uint8_t op = aml[*pos];
  if (op == 0x00u) { *out = 0u; *pos += 1u; return 0; }
  if (op == 0x01u) { *out = 1u; *pos += 1u; return 0; }
  if (op == 0xFFu) { *out = UINT64_MAX; *pos += 1u; return 0; }
  if (op == 0x0Au && *pos + 2u <= end) {
    *out = aml[*pos + 1u]; *pos += 2u; return 0;
  }
  if (op == 0x0Bu && *pos + 3u <= end) {
    *out = (uint64_t)aml[*pos + 1u] | ((uint64_t)aml[*pos + 2u] << 8);
    *pos += 3u;
    return 0;
  }
  if (op == 0x0Cu && *pos + 5u <= end) {
    *out = (uint64_t)aml[*pos + 1u] | ((uint64_t)aml[*pos + 2u] << 8) |
           ((uint64_t)aml[*pos + 3u] << 16) | ((uint64_t)aml[*pos + 4u] << 24);
    *pos += 5u;
    return 0;
  }
  if (op == 0x0Eu && *pos + 9u <= end) {
    uint64_t v = 0u;
    for (uint32_t i = 0u; i < 8u; ++i) {
      v |= (uint64_t)aml[*pos + 1u + i] << (8u * i);
    }
    *out = v;
    *pos += 9u;
    return 0;
  }
  return -1;
}

static int skip_object_depth(const uint8_t *aml, uint32_t end, uint32_t *pos,
                             unsigned depth) {
  if (!aml || !pos || *pos >= end || depth > 16u) return -1;
  uint64_t dummy = 0u;
  if (aml_parse_const_int(aml, end, pos, &dummy) == 0) return 0;

  uint8_t op = aml[*pos];
  if (op == 0x0Du) { /* StringPrefix */
    uint32_t p = *pos + 1u;
    while (p < end && aml[p] != 0u) ++p;
    if (p >= end) return -1;
    *pos = p + 1u;
    return 0;
  }
  if (op == 0x11u || op == 0x12u || op == 0x13u) { /* Buffer / Package / VarPkg */
    uint32_t p = *pos + 1u;
    uint32_t pkg_end = 0u;
    if (aml_parse_pkg_length(aml, end, &p, &pkg_end) != 0) return -1;
    *pos = pkg_end;
    return 0;
  }
  if ((op >= 0x60u && op <= 0x6Eu) || op == 0xA3u) { /* Local/Arg/Noop */
    *pos += 1u;
    return 0;
  }
  if (op == 0x5Bu) {
    if (*pos + 1u >= end) return -1;
    uint8_t sub = aml[*pos + 1u];
    if (sub == 0x31u) { *pos += 2u; return 0; } /* DebugOp */
    if (sub == 0x12u) { /* CondRefOf */
      *pos += 2u;
      if (skip_object_depth(aml, end, pos, depth + 1u) != 0) return -1;
      return skip_object_depth(aml, end, pos, depth + 1u);
    }
    if (sub == 0x23u) { /* Acquire */
      *pos += 2u;
      struct aml_parsed_name nm;
      if (aml_parse_name_string(aml, end, pos, &nm) != 0 || *pos + 2u > end) {
        return -1;
      }
      *pos += 2u;
      return 0;
    }
    if (sub == 0x27u) { /* Release */
      *pos += 2u;
      struct aml_parsed_name nm;
      return aml_parse_name_string(aml, end, pos, &nm);
    }
    if (sub == 0x21u || sub == 0x22u) { /* Stall / Sleep */
      *pos += 2u;
      return skip_object_depth(aml, end, pos, depth + 1u);
    }
    return -1;
  }
  /* Unary ops: Not, Increment, Decrement, SizeOf, DerefOf, ToInteger, LNot */
  if (op == 0x80u || op == 0x75u || op == 0x76u || op == 0x87u ||
      op == 0x83u || op == 0x99u || op == 0x92u) {
    *pos += 1u;
    if (op == 0x92u && *pos < end &&
        (aml[*pos] == 0x93u || aml[*pos] == 0x94u || aml[*pos] == 0x95u)) {
      *pos += 1u;
      if (skip_object_depth(aml, end, pos, depth + 1u) != 0) return -1;
      return skip_object_depth(aml, end, pos, depth + 1u);
    }
    if (op == 0x80u) { /* Not(Operand, Target) */
      if (skip_object_depth(aml, end, pos, depth + 1u) != 0) return -1;
      return skip_object_depth(aml, end, pos, depth + 1u);
    }
    return skip_object_depth(aml, end, pos, depth + 1u);
  }
  /* Binary + Target ops: Add..Xor (0x72..0x7F excluding 75,76,78) */
  if (op == 0x72u || op == 0x74u || op == 0x77u || op == 0x79u ||
      op == 0x7Au || op == 0x7Bu || op == 0x7Cu || op == 0x7Du ||
      op == 0x7Eu || op == 0x7Fu || op == 0x88u) {
    *pos += 1u;
    for (int i = 0; i < 3; ++i) {
      if (skip_object_depth(aml, end, pos, depth + 1u) != 0) return -1;
    }
    return 0;
  }
  if (op == 0x78u) { /* Divide(Dividend, Divisor, Remainder, Quotient) */
    *pos += 1u;
    for (int i = 0; i < 4; ++i) {
      if (skip_object_depth(aml, end, pos, depth + 1u) != 0) return -1;
    }
    return 0;
  }
  /* Pure binary ops: Store, LAnd, LOr, LEqual, LGreater, LLess */
  if (op == 0x70u || op == 0x90u || op == 0x91u ||
      op == 0x93u || op == 0x94u || op == 0x95u || op == 0x86u) {
    *pos += 1u;
    if (skip_object_depth(aml, end, pos, depth + 1u) != 0) return -1;
    return skip_object_depth(aml, end, pos, depth + 1u);
  }
  /* NameString (includes 0x00, 0x5C, 0x5E, 0x2E, 0x2F, NameSeg) */
  struct aml_parsed_name nm;
  return aml_parse_name_string(aml, end, pos, &nm);
}

int aml_skip_object(const uint8_t *aml, uint32_t end, uint32_t *pos) {
  return skip_object_depth(aml, end, pos, 0u);
}

void acpi_aml_ns_init(struct acpi_aml_ns *ns) {
  if (!ns) return;
  aml_zero_bytes(ns, sizeof(*ns));
  ns->node_count = 1u;
  ns->nodes[0].kind = ACPI_AML_NODE_ROOT;
  ns->nodes[0].parent = -1;
  ns->nodes[0].ref_node = -1;
  ns->nodes[0].aux_node = -1;
  ns->nodes[0].name[0] = '\\';
}

int16_t acpi_aml_find_child(const struct acpi_aml_ns *ns, int16_t parent,
                            const char name[4]) {
  if (!ns || !name || parent < 0 || (uint16_t)parent >= ns->node_count) {
    return -1;
  }
  for (uint16_t i = 1u; i < ns->node_count; ++i) {
    if (ns->nodes[i].parent == parent &&
        aml_name_eq(ns->nodes[i].name, name)) {
      return (int16_t)i;
    }
  }
  return -1;
}

int16_t aml_resolve_parsed_name(const struct acpi_aml_ns *ns, int16_t scope,
                                const struct aml_parsed_name *name,
                                int search_parents) {
  if (!ns || !name || ns->node_count == 0u) return -1;
  int16_t base = name->from_root ? 0 : scope;
  if (base < 0 || (uint16_t)base >= ns->node_count) return -1;

  for (uint8_t u = 0u; u < name->parent_ups; ++u) {
    if (ns->nodes[base].parent < 0) return -1;
    base = ns->nodes[base].parent;
  }
  if (name->seg_count == 0u) return base;

  /* Single-segment relative name searches enclosing scopes per ACPI §5.3. */
  if (search_parents && !name->from_root && name->parent_ups == 0u &&
      name->seg_count == 1u) {
    int16_t cur = base;
    while (cur >= 0) {
      int16_t hit = acpi_aml_find_child(ns, cur, name->segs[0]);
      if (hit >= 0) return hit;
      cur = ns->nodes[cur].parent;
    }
    return -1;
  }

  int16_t cur = base;
  for (uint8_t s = 0u; s < name->seg_count; ++s) {
    cur = acpi_aml_find_child(ns, cur, name->segs[s]);
    if (cur < 0) return -1;
  }
  return cur;
}

int16_t acpi_aml_resolve_path(const struct acpi_aml_ns *ns, int16_t scope,
                              const char *path) {
  if (!ns || !path || !path[0]) return -1;
  uint8_t from_root = 0u;
  size_t idx = 0u;
  if (path[0] == '\\') {
    from_root = 1u;
    idx = 1u;
  }
  int16_t cur = from_root ? 0 : scope;
  if (cur < 0 || (uint16_t)cur >= ns->node_count) return -1;
  while (path[idx]) {
    if (path[idx] == '.') { ++idx; continue; }
    char seg[4] = {'_', '_', '_', '_'};
    size_t len = 0u;
    while (path[idx] && path[idx] != '.') {
      if (len >= 4u) return -1;
      seg[len++] = path[idx++];
    }
    cur = acpi_aml_find_child(ns, cur, seg);
    if (cur < 0) return -1;
  }
  return cur;
}

static int16_t add_node(struct acpi_aml_ns *ns, int16_t parent,
                        const char name[4], uint8_t kind, uint8_t table_idx) {
  int16_t existing = acpi_aml_find_child(ns, parent, name);
  if (existing >= 0) {
    if (kind != ACPI_AML_NODE_SCOPE &&
        ns->nodes[existing].kind == ACPI_AML_NODE_SCOPE) {
      ns->nodes[existing].kind = kind;
    }
    return existing;
  }
  if (ns->node_count >= ACPI_AML_MAX_NODES) {
    ns->truncated = 1u;
    return -1;
  }
  int16_t idx = (int16_t)ns->node_count++;
  struct acpi_aml_node *n = &ns->nodes[idx];
  aml_zero_bytes(n, sizeof(*n));
  n->kind = kind;
  n->parent = parent;
  n->ref_node = -1;
  n->aux_node = -1;
  n->table_idx = table_idx;
  aml_copy_bytes(n->name, name, 4u);
  return idx;
}

static int16_t ensure_name_path(struct acpi_aml_ns *ns, int16_t scope,
                                const struct aml_parsed_name *nm,
                                uint8_t leaf_kind, uint8_t table_idx) {
  int16_t cur = nm->from_root ? 0 : scope;
  if (cur < 0 || (uint16_t)cur >= ns->node_count) return -1;
  for (uint8_t u = 0u; u < nm->parent_ups; ++u) {
    if (ns->nodes[cur].parent < 0) return -1;
    cur = ns->nodes[cur].parent;
  }
  if (nm->seg_count == 0u) return cur;
  for (uint8_t s = 0u; s + 1u < nm->seg_count; ++s) {
    cur = add_node(ns, cur, nm->segs[s], ACPI_AML_NODE_SCOPE, table_idx);
    if (cur < 0) return -1;
  }
  return add_node(ns, cur, nm->segs[nm->seg_count - 1u], leaf_kind, table_idx);
}

static void parse_field_list(struct acpi_aml_ns *ns, int16_t scope,
                             uint8_t table_idx, const uint8_t *aml,
                             uint32_t start, uint32_t end,
                             uint8_t kind, int16_t ref_node,
                             int16_t aux_node, uint8_t flags) {
  uint32_t pos = start;
  uint32_t bit_off = 0u;
  uint8_t access_raw = (uint8_t)(flags & 0x0Fu);
  uint8_t access_bytes = access_raw == 1u ? 1u :
                         access_raw == 2u ? 2u :
                         access_raw == 3u ? 4u :
                         access_raw == 4u ? 8u : 1u;
  while (pos < end) {
    uint8_t b = aml[pos];
    if (b == 0x00u) { /* ReservedField */
      ++pos;
      if (pos >= end) return;
      uint8_t follow = (uint8_t)((aml[pos] >> 6) & 0x03u);
      if (pos + 1u + follow > end || (follow && (aml[pos] & 0x30u))) return;
      uint32_t bits = follow == 0u ? (uint32_t)(aml[pos] & 0x3Fu)
                                   : (uint32_t)(aml[pos] & 0x0Fu);
      for (uint8_t i = 0u; i < follow; ++i) {
        bits |= (uint32_t)aml[pos + 1u + i] << (4u + 8u * (uint32_t)i);
      }
      pos += 1u + (uint32_t)follow;
      bit_off += bits;
      continue;
    }
    if (b == 0x01u) { /* AccessField */
      if (pos + 3u > end) return;
      access_raw = (uint8_t)(aml[pos + 1u] & 0x0Fu);
      access_bytes = access_raw == 1u ? 1u : access_raw == 2u ? 2u :
                     access_raw == 3u ? 4u : access_raw == 4u ? 8u : 1u;
      pos += 3u;
      continue;
    }
    if (b == 0x03u) { /* ExtendedAccessField */
      if (pos + 4u > end) return;
      pos += 4u;
      continue;
    }
    if (b == 0x02u) { /* ConnectField */
      ++pos;
      if (pos < end && aml[pos] == 0x11u) {
        uint32_t pkg_end = 0u;
        ++pos;
        if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return;
        pos = pkg_end;
      } else {
        struct aml_parsed_name nm;
        if (aml_parse_name_string(aml, end, &pos, &nm) != 0) return;
      }
      continue;
    }
    char seg[4];
    if (parse_name_seg(aml, end, &pos, seg) != 0) return;
    if (pos >= end) return;
    uint8_t follow = (uint8_t)((aml[pos] >> 6) & 0x03u);
    if (pos + 1u + follow > end) return;
    uint32_t bits = follow == 0u ? (uint32_t)(aml[pos] & 0x3Fu)
                                 : (uint32_t)(aml[pos] & 0x0Fu);
    for (uint8_t i = 0u; i < follow; ++i) {
      bits |= (uint32_t)aml[pos + 1u + i] << (4u + 8u * (uint32_t)i);
    }
    pos += 1u + (uint32_t)follow;
    if (bits > 0u && bits <= 64u) {
      int16_t fn = add_node(ns, scope, seg, kind, table_idx);
      if (fn >= 0) {
        ns->nodes[fn].ref_node = ref_node;
        ns->nodes[fn].aux_node = aux_node;
        ns->nodes[fn].bit_offset = bit_off;
        ns->nodes[fn].bit_width = (uint16_t)bits;
        ns->nodes[fn].access_bytes = access_bytes;
        ns->nodes[fn].lock_rule = (uint8_t)((flags >> 4) & 0x01u);
        ns->nodes[fn].update_rule = (uint8_t)((flags >> 5) & 0x03u);
      }
    }
    bit_off += bits;
  }
}

static int index_block(struct acpi_aml_ns *ns, int16_t scope,
                       uint8_t table_idx, const uint8_t *aml,
                       uint32_t start, uint32_t end, unsigned depth) {
  if (depth > ACPI_AML_MAX_SCOPE_DEPTH) return 0;
  uint32_t pos = start;
  while (pos < end) {
    uint8_t op = aml[pos];
    if (op == 0x10u) { /* ScopeOp */
      ++pos;
      uint32_t pkg_end = 0u;
      struct aml_parsed_name nm;
      if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return -1;
      if (aml_parse_name_string(aml, pkg_end, &pos, &nm) != 0) return -1;
      int16_t target = ensure_name_path(ns, scope, &nm, ACPI_AML_NODE_SCOPE, table_idx);
      if (target >= 0) {
        if (index_block(ns, target, table_idx, aml, pos, pkg_end, depth + 1u) != 0) {
          return -1;
        }
      }
      pos = pkg_end;
      continue;
    }
    if (op == 0x08u) { /* NameOp */
      ++pos;
      struct aml_parsed_name nm;
      if (aml_parse_name_string(aml, end, &pos, &nm) != 0) return -1;
      uint32_t val_off = pos;
      if (aml_skip_object(aml, end, &pos) != 0) return -1;
      int16_t node = ensure_name_path(ns, scope, &nm, ACPI_AML_NODE_NAME, table_idx);
      if (node >= 0) {
        ns->nodes[node].table_idx = table_idx;
        ns->nodes[node].body_offset = val_off;
        ns->nodes[node].body_length = pos - val_off;
      }
      continue;
    }
    if (op == 0x14u) { /* MethodOp */
      ++pos;
      uint32_t pkg_end = 0u;
      struct aml_parsed_name nm;
      if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return -1;
      if (aml_parse_name_string(aml, pkg_end, &pos, &nm) != 0 || pos >= pkg_end) {
        return -1;
      }
      uint8_t flags = aml[pos++];
      int16_t node = ensure_name_path(ns, scope, &nm, ACPI_AML_NODE_METHOD, table_idx);
      if (node >= 0) {
        ns->nodes[node].table_idx = table_idx;
        ns->nodes[node].arg_count = (uint8_t)(flags & 0x07u);
        ns->nodes[node].body_offset = pos;
        ns->nodes[node].body_length = pkg_end - pos;
      }
      pos = pkg_end;
      continue;
    }
    if (op == 0x06u) { /* AliasOp */
      ++pos;
      struct aml_parsed_name src, alias;
      if (aml_parse_name_string(aml, end, &pos, &src) != 0 ||
          aml_parse_name_string(aml, end, &pos, &alias) != 0) {
        return -1;
      }
      int16_t target = aml_resolve_parsed_name(ns, scope, &src, 1);
      int16_t node = ensure_name_path(ns, scope, &alias, ACPI_AML_NODE_ALIAS, table_idx);
      if (node >= 0) ns->nodes[node].ref_node = target;
      continue;
    }
    if (op == 0x15u) { /* ExternalOp */
      ++pos;
      struct aml_parsed_name nm;
      if (aml_parse_name_string(aml, end, &pos, &nm) != 0 || pos + 2u > end) {
        return -1;
      }
      pos += 2u;
      continue;
    }
    if (op == 0xA0u || op == 0xA1u || op == 0xA2u) { /* If / Else / While */
      ++pos;
      uint32_t pkg_end = 0u;
      if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return -1;
      pos = pkg_end;
      continue;
    }
    if (op == 0xA3u) { ++pos; continue; } /* NoopOp */
    if (op == 0x8Au || op == 0x8Bu || op == 0x8Cu || op == 0x8Du || op == 0x8Fu) {
      /* Create*Field(SourceBuff, Index, NameString) */
      ++pos;
      struct aml_parsed_name nm;
      if (aml_skip_object(aml, end, &pos) != 0 ||
          aml_skip_object(aml, end, &pos) != 0 ||
          aml_parse_name_string(aml, end, &pos, &nm) != 0) {
        return 0;
      }
      continue;
    }
    if (op == 0x5Bu) {
      if (pos + 1u >= end) return -1;
      uint8_t sub = aml[pos + 1u];
      pos += 2u;
      if (sub == 0x82u || sub == 0x85u) { /* DeviceOp / ThermalZoneOp */
        uint32_t pkg_end = 0u;
        struct aml_parsed_name nm;
        if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return -1;
        if (aml_parse_name_string(aml, pkg_end, &pos, &nm) != 0) return -1;
        uint8_t k = sub == 0x82u ? ACPI_AML_NODE_DEVICE : ACPI_AML_NODE_THERMAL_ZONE;
        int16_t dev = ensure_name_path(ns, scope, &nm, k, table_idx);
        if (dev >= 0) {
          if (index_block(ns, dev, table_idx, aml, pos, pkg_end, depth + 1u) != 0) {
            return -1;
          }
        }
        pos = pkg_end;
        continue;
      }
      if (sub == 0x83u || sub == 0x84u) { /* ProcessorOp / PowerResOp */
        uint32_t pkg_end = 0u;
        struct aml_parsed_name nm;
        uint32_t extra = sub == 0x83u ? 6u : 3u;
        if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return -1;
        if (aml_parse_name_string(aml, pkg_end, &pos, &nm) != 0 ||
            pos + extra > pkg_end) {
          return -1;
        }
        pos += extra;
        int16_t sc = ensure_name_path(ns, scope, &nm, ACPI_AML_NODE_SCOPE, table_idx);
        if (sc >= 0) {
          if (index_block(ns, sc, table_idx, aml, pos, pkg_end, depth + 1u) != 0) {
            return -1;
          }
        }
        pos = pkg_end;
        continue;
      }
      if (sub == 0x80u) { /* OperationRegionOp */
        struct aml_parsed_name nm;
        if (aml_parse_name_string(aml, end, &pos, &nm) != 0 || pos >= end) {
          return -1;
        }
        uint8_t space = aml[pos++];
        uint64_t r_off = 0u, r_len = 0u;
        int have_off = aml_parse_const_int(aml, end, &pos, &r_off) == 0;
        if (!have_off && aml_skip_object(aml, end, &pos) != 0) return -1;
        int have_len = aml_parse_const_int(aml, end, &pos, &r_len) == 0;
        if (!have_len && aml_skip_object(aml, end, &pos) != 0) return -1;
        int16_t node = ensure_name_path(ns, scope, &nm, ACPI_AML_NODE_OPREGION, table_idx);
        if (node >= 0 && have_off && have_len) {
          ns->nodes[node].space_id = space;
          ns->nodes[node].region_offset = r_off;
          ns->nodes[node].region_length = r_len;
        }
        continue;
      }
      if (sub == 0x81u) { /* FieldOp */
        uint32_t pkg_end = 0u;
        struct aml_parsed_name rnm;
        if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return -1;
        if (aml_parse_name_string(aml, pkg_end, &pos, &rnm) != 0 || pos >= pkg_end) {
          return -1;
        }
        uint8_t flags = aml[pos++];
        int16_t reg = aml_resolve_parsed_name(ns, scope, &rnm, 1);
        parse_field_list(ns, scope, table_idx, aml, pos, pkg_end,
                         ACPI_AML_NODE_FIELD, reg, -1, flags);
        pos = pkg_end;
        continue;
      }
      if (sub == 0x86u) { /* IndexFieldOp */
        uint32_t pkg_end = 0u;
        struct aml_parsed_name inm, dnm;
        if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return -1;
        if (aml_parse_name_string(aml, pkg_end, &pos, &inm) != 0 ||
            aml_parse_name_string(aml, pkg_end, &pos, &dnm) != 0 ||
            pos >= pkg_end) {
          return -1;
        }
        uint8_t flags = aml[pos++];
        int16_t idx_node = aml_resolve_parsed_name(ns, scope, &inm, 1);
        int16_t dat_node = aml_resolve_parsed_name(ns, scope, &dnm, 1);
        parse_field_list(ns, scope, table_idx, aml, pos, pkg_end,
                         ACPI_AML_NODE_INDEX_FIELD, idx_node, dat_node, flags);
        pos = pkg_end;
        continue;
      }
      if (sub == 0x87u || sub == 0x88u) { /* BankField / DataRegion */
        uint32_t pkg_end = 0u;
        if (sub == 0x87u) {
          if (aml_parse_pkg_length(aml, end, &pos, &pkg_end) != 0) return -1;
          pos = pkg_end;
        } else {
          struct aml_parsed_name nm;
          if (aml_parse_name_string(aml, end, &pos, &nm) != 0 ||
              aml_skip_object(aml, end, &pos) != 0 ||
              aml_skip_object(aml, end, &pos) != 0 ||
              aml_skip_object(aml, end, &pos) != 0) {
            return 0;
          }
        }
        continue;
      }
      if (sub == 0x01u) { /* MutexOp */
        struct aml_parsed_name nm;
        if (aml_parse_name_string(aml, end, &pos, &nm) != 0 || pos >= end) return -1;
        ++pos;
        continue;
      }
      if (sub == 0x02u) { /* EventOp */
        struct aml_parsed_name nm;
        if (aml_parse_name_string(aml, end, &pos, &nm) != 0) return -1;
        continue;
      }
      /* Unknown extended op at module scope: stop this block safely. */
      return 0;
    }
    /* Unknown/dynamic statement at module scope: stop this block without failing sibling tables. */
    if (aml_skip_object(aml, end, &pos) == 0) continue;
    return 0;
  }
  return 0;
}

int acpi_aml_index_table(struct acpi_aml_ns *ns, uint8_t table_idx,
                         const uint8_t *aml, uint32_t aml_len) {
  if (!ns || !aml || ns->node_count == 0u || table_idx >= ACPI_AML_MAX_TABLES) {
    return -1;
  }
  return index_block(ns, 0, table_idx, aml, 0u, aml_len, 0u);
}

void acpi_aml_decode_eisa_id(uint32_t eisa_id, char out[8]) {
  static const char hex[] = "0123456789ABCDEF";
  /* EISA IDs in ACPI are little-endian DWORD representing big-endian compressed ID */
  uint32_t be = ((eisa_id & 0xFFu) << 24) |
                ((eisa_id & 0xFF00u) << 8) |
                ((eisa_id >> 8) & 0xFF00u) |
                ((eisa_id >> 24) & 0xFFu);
  out[0] = (char)('@' + ((be >> 26) & 0x1Fu));
  out[1] = (char)('@' + ((be >> 21) & 0x1Fu));
  out[2] = (char)('@' + ((be >> 16) & 0x1Fu));
  out[3] = hex[(be >> 12) & 0x0Fu];
  out[4] = hex[(be >> 8) & 0x0Fu];
  out[5] = hex[(be >> 4) & 0x0Fu];
  out[6] = hex[be & 0x0Fu];
  out[7] = '\0';
}
