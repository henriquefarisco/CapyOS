#ifndef CAPYOS_CAPYGFX_BROWSER_YOUTUBE_INTERNAL_H
#define CAPYOS_CAPYGFX_BROWSER_YOUTUBE_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

struct yt_buf {
  char *dst;
  size_t cap;
  size_t len;
};

static inline void yb_init(struct yt_buf *b, char *dst, size_t cap) {
  b->dst = dst;
  b->cap = cap;
  b->len = 0u;
  if (dst && cap > 0u) dst[0] = '\0';
}

static inline void yb_ch(struct yt_buf *b, char c) {
  if (!b->dst || b->len + 1u >= b->cap) return;
  b->dst[b->len++] = c;
  b->dst[b->len] = '\0';
}

static inline void yb_str(struct yt_buf *b, const char *s) {
  size_t i = 0u;
  if (!s) return;
  while (s[i]) yb_ch(b, s[i++]);
}

static inline void yb_u32(struct yt_buf *b, uint32_t v) {
  char tmp[16];
  size_t n = 0u;
  if (v == 0u) {
    yb_ch(b, '0');
    return;
  }
  while (v > 0u && n < sizeof(tmp)) {
    tmp[n++] = (char)('0' + (v % 10u));
    v /= 10u;
  }
  while (n > 0u) yb_ch(b, tmp[--n]);
}

static inline void yb_html_esc(struct yt_buf *b, const char *s) {
  size_t i = 0u;
  if (!s) return;
  while (s[i]) {
    char c = s[i++];
    if (c == '&') yb_str(b, "&amp;");
    else if (c == '<') yb_str(b, "&lt;");
    else if (c == '>') yb_str(b, "&gt;");
    else if (c == '"') yb_str(b, "&quot;");
    else if (c == '\'') yb_str(b, "&#39;");
    else if ((unsigned char)c >= 0x20u) yb_ch(b, c);
  }
}

static inline int yt_eq_str(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i] && a[i] == b[i]) i++;
  return a[i] == '\0' && b[i] == '\0';
}

#endif /* CAPYOS_CAPYGFX_BROWSER_YOUTUBE_INTERNAL_H */
