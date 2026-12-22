/*
 * userland/bin/capybrowse/browser_iframe_sandbox.c
 *
 * P16b-1 (Etapa 16B): Freestanding iframe sandbox and postMessage policy.
 */
#include "browser_iframe_sandbox.h"

static char sbx_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static size_t sbx_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static int sbx_eq_ci_range(const char *s, size_t len, const char *lit) {
  size_t i = 0u;
  while (i < len && lit[i]) {
    if (sbx_lower(s[i]) != sbx_lower(lit[i])) return 0;
    i++;
  }
  return i == len && lit[i] == '\0';
}

static int sbx_eq_ci(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (sbx_lower(a[i]) != sbx_lower(b[i])) return 0;
    i++;
  }
  return a[i] == '\0' && b[i] == '\0';
}

static int sbx_copy(char *dst, size_t cap, const char *src) {
  size_t len = sbx_strlen(src);
  size_t i;
  if (!dst || cap == 0u || !src || len + 1u > cap) return -1;
  for (i = 0u; i <= len; ++i) dst[i] = src[i];
  return 0;
}

static int sbx_is_ws(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

uint32_t browser_sandbox_parse(int has_attr, const char *attr_val) {
  uint32_t flags = 0u;
  size_t i = 0u;
  if (!has_attr) return 0u;
  flags |= CAPY_SBX_PRESENT;
  if (!attr_val) return flags;
  while (attr_val[i]) {
    size_t start, len;
    while (attr_val[i] && sbx_is_ws(attr_val[i])) i++;
    start = i;
    while (attr_val[i] && !sbx_is_ws(attr_val[i])) i++;
    len = i - start;
    if (len == 0u) continue;
    if (sbx_eq_ci_range(attr_val + start, len, "allow-scripts"))
      flags |= CAPY_SBX_ALLOW_SCRIPTS;
    else if (sbx_eq_ci_range(attr_val + start, len, "allow-same-origin"))
      flags |= CAPY_SBX_ALLOW_SAME_ORIG;
    else if (sbx_eq_ci_range(attr_val + start, len, "allow-forms"))
      flags |= CAPY_SBX_ALLOW_FORMS;
    else if (sbx_eq_ci_range(attr_val + start, len, "allow-popups"))
      flags |= CAPY_SBX_ALLOW_POPUPS;
    else if (sbx_eq_ci_range(attr_val + start, len, "allow-top-navigation"))
      flags |= CAPY_SBX_ALLOW_TOP_NAV;
    else if (sbx_eq_ci_range(attr_val + start, len, "allow-downloads"))
      flags |= CAPY_SBX_ALLOW_DOWNLOADS;
    else if (sbx_eq_ci_range(attr_val + start, len, "allow-modals"))
      flags |= CAPY_SBX_ALLOW_MODALS;
  }
  return flags;
}

int browser_sandbox_effective_origin(uint32_t sbx_flags,
                                     const char *doc_origin,
                                     char *out_origin, size_t out_cap) {
  if (!out_origin || out_cap < 5u) return -1;
  if ((sbx_flags & CAPY_SBX_PRESENT) &&
      !(sbx_flags & CAPY_SBX_ALLOW_SAME_ORIG)) {
    return sbx_copy(out_origin, out_cap, "null");
  }
  if (!doc_origin || !doc_origin[0]) return sbx_copy(out_origin, out_cap, "null");
  return sbx_copy(out_origin, out_cap, doc_origin);
}

int browser_sandbox_allows_script(uint32_t sbx_flags) {
  if (!(sbx_flags & CAPY_SBX_PRESENT)) return 1;
  return (sbx_flags & CAPY_SBX_ALLOW_SCRIPTS) ? 1 : 0;
}

int browser_sandbox_allows_form(uint32_t sbx_flags) {
  if (!(sbx_flags & CAPY_SBX_PRESENT)) return 1;
  return (sbx_flags & CAPY_SBX_ALLOW_FORMS) ? 1 : 0;
}

int browser_sandbox_allows_top_nav(uint32_t sbx_flags) {
  if (!(sbx_flags & CAPY_SBX_PRESENT)) return 1;
  return (sbx_flags & CAPY_SBX_ALLOW_TOP_NAV) ? 1 : 0;
}

int browser_sandbox_allows_download(uint32_t sbx_flags) {
  if (!(sbx_flags & CAPY_SBX_PRESENT)) return 1;
  return (sbx_flags & CAPY_SBX_ALLOW_DOWNLOADS) ? 1 : 0;
}

int browser_pm_origin_matches(const char *target_origin,
                              const char *receiver_origin) {
  if (!target_origin || !target_origin[0] || !receiver_origin ||
      !receiver_origin[0])
    return 0;
  if (target_origin[0] == '*' && target_origin[1] == '\0') return 1;
  /* Opaque "null" origins never match an explicit targetOrigin string. */
  if (sbx_eq_ci(receiver_origin, "null") || sbx_eq_ci(target_origin, "null"))
    return 0;
  return sbx_eq_ci(target_origin, receiver_origin);
}

void browser_pm_queue_init(struct capy_pm_queue *q) {
  if (!q) return;
  q->head = 0u;
  q->tail = 0u;
  q->count = 0u;
}

int browser_pm_post(struct capy_pm_queue *q, uint32_t target_frame_id,
                    const char *source_origin, const char *target_origin,
                    const char *receiver_origin, const char *data) {
  struct capy_post_message *slot;
  if (!q || !source_origin || !target_origin || !receiver_origin || !data)
    return -1;
  if (!browser_pm_origin_matches(target_origin, receiver_origin)) return -1;
  if (q->count >= CAPY_PM_MAX_QUEUE) return -2;
  slot = &q->items[q->tail];
  if (sbx_copy(slot->source_origin, sizeof(slot->source_origin), source_origin) != 0 ||
      sbx_copy(slot->target_origin, sizeof(slot->target_origin), target_origin) != 0 ||
      sbx_copy(slot->data, sizeof(slot->data), data) != 0)
    return -1;
  slot->target_frame_id = target_frame_id;
  q->tail = (q->tail + 1u) % CAPY_PM_MAX_QUEUE;
  q->count++;
  return 0;
}

int browser_pm_dequeue(struct capy_pm_queue *q, struct capy_post_message *out) {
  if (!q || !out || q->count == 0u) return 0;
  *out = q->items[q->head];
  q->head = (q->head + 1u) % CAPY_PM_MAX_QUEUE;
  q->count--;
  return 1;
}
