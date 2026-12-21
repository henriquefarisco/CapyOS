/*
 * userland/bin/capygfx/browser_youtube.c — Pure freestanding YouTube detector,
 * metadata/stream/storyboard parser, and clean CapyBrowser HTML synthesizer.
 */
#include "browser_youtube.h"
#include "browser_youtube_internal.h"

static char yt_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int yt_is_id_char(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '-' || c == '_';
}

static size_t yt_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static int yt_eq(const char *a, const char *b) { return yt_eq_str(a, b); }

static int yt_eq_ci_n(const char *a, size_t len, const char *lit) {
  size_t i = 0u;
  while (lit[i]) {
    if (i >= len || yt_lower(a[i]) != yt_lower(lit[i])) return 0;
    i++;
  }
  return i == len;
}

static int yt_prefix_ci(const char *s, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    if (!s[i] || yt_lower(s[i]) != yt_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

static int yt_valid_id(const char *id) {
  size_t i;
  if (!id) return 0;
  for (i = 0u; i < BROWSER_YT_ID_LEN; ++i) {
    if (!yt_is_id_char(id[i])) return 0;
  }
  return id[BROWSER_YT_ID_LEN] == '\0';
}

static void yt_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0u; i < n; ++i) p[i] = 0u;
}

static void yt_copy(char *dst, size_t cap, const char *src, size_t len) {
  size_t i;
  if (!dst || cap == 0u) return;
  for (i = 0u; i < len && i + 1u < cap; ++i) dst[i] = src[i];
  dst[i] = '\0';
}

static int yt_hexval(char c) {
  if (c >= '0' && c <= '9') return (int)(c - '0');
  if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
  if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
  return -1;
}

static size_t yt_find(const char *hay, size_t hlen, size_t start,
                      const char *needle) {
  size_t nlen = yt_strlen(needle);
  size_t i, j;
  if (!hay || !needle || nlen == 0u || start > hlen || nlen > hlen - start) {
    return hlen;
  }
  for (i = start; i + nlen <= hlen; ++i) {
    if (hay[i] != needle[0]) continue;
    for (j = 1u; j < nlen && hay[i + j] == needle[j]; ++j) {
    }
    if (j == nlen) return i;
  }
  return hlen;
}

static int yt_extract_host(const char *url, const char **host_out,
                           size_t *host_len_out, const char **path_out) {
  const char *p = url;
  const char *h;
  size_t hlen = 0u;
  if (!url) return 0;
  if (yt_prefix_ci(p, "https://")) p += 8u;
  else if (yt_prefix_ci(p, "http://")) p += 7u;
  else return 0;
  h = p;
  while (p[hlen] && p[hlen] != '/' && p[hlen] != '?' && p[hlen] != '#' &&
         p[hlen] != ':') {
    hlen++;
  }
  if (hlen == 0u) return 0;
  *host_out = h;
  *host_len_out = hlen;
  p += hlen;
  if (*p == ':') {
    p++;
    while (*p >= '0' && *p <= '9') p++;
  }
  *path_out = p;
  return 1;
}

int browser_youtube_is_url(const char *url) {
  const char *host = 0, *path = 0;
  size_t hlen = 0u;
  if (!yt_extract_host(url, &host, &hlen, &path)) return 0;
  return yt_eq_ci_n(host, hlen, "youtube.com") ||
         yt_eq_ci_n(host, hlen, "www.youtube.com") ||
         yt_eq_ci_n(host, hlen, "m.youtube.com") ||
         yt_eq_ci_n(host, hlen, "youtu.be");
}

static int yt_take_id(const char *p, char *out_id, size_t cap) {
  size_t i;
  if (!p || !out_id || cap <= BROWSER_YT_ID_LEN) return 0;
  for (i = 0u; i < BROWSER_YT_ID_LEN; ++i) {
    if (!yt_is_id_char(p[i])) return 0;
  }
  if (yt_is_id_char(p[BROWSER_YT_ID_LEN])) return 0;
  for (i = 0u; i < BROWSER_YT_ID_LEN; ++i) out_id[i] = p[i];
  out_id[BROWSER_YT_ID_LEN] = '\0';
  return 1;
}

int browser_youtube_extract_video_id(const char *url, char *out_id,
                                     size_t cap) {
  const char *host = 0, *path = 0;
  size_t hlen = 0u;
  if (!out_id || cap == 0u) return 0;
  out_id[0] = '\0';
  if (!yt_extract_host(url, &host, &hlen, &path)) return 0;
  if (yt_eq_ci_n(host, hlen, "youtu.be")) {
    if (path[0] == '/') return yt_take_id(path + 1u, out_id, cap);
    return 0;
  }
  if (!yt_eq_ci_n(host, hlen, "youtube.com") &&
      !yt_eq_ci_n(host, hlen, "www.youtube.com") &&
      !yt_eq_ci_n(host, hlen, "m.youtube.com")) {
    return 0;
  }
  if (yt_prefix_ci(path, "/shorts/")) return yt_take_id(path + 8u, out_id, cap);
  if (yt_prefix_ci(path, "/embed/")) return yt_take_id(path + 7u, out_id, cap);
  if (yt_prefix_ci(path, "/live/")) return yt_take_id(path + 6u, out_id, cap);
  if (yt_prefix_ci(path, "/watch")) {
    const char *q = path;
    while (*q && *q != '?') q++;
    if (*q != '?') return 0;
    q++;
    while (*q && *q != '#') {
      if ((q[0] == 'v' || q[0] == 'V') && q[1] == '=') {
        return yt_take_id(q + 2u, out_id, cap);
      }
      while (*q && *q != '&' && *q != '#') q++;
      if (*q == '&') q++;
    }
  }
  return 0;
}

static size_t yt_skip_ws(const char *src, size_t len, size_t pos);
static int yt_read_json_str(const char *src, size_t len, size_t pos,
                            char *out, size_t cap, size_t *end_pos);

int browser_youtube_extract_api_key(const char *html, size_t html_len,
                                    char *out_key, size_t key_cap) {
  size_t pos;
  if (!html || html_len == 0u || !out_key || key_cap < 16u) return 0;
  out_key[0] = '\0';
  pos = yt_find(html, html_len, 0u, "\"INNERTUBE_API_KEY\"");
  if (pos >= html_len) return 0;
  pos = yt_skip_ws(html, html_len, pos + 19u);
  if (pos >= html_len || html[pos] != ':') return 0;
  pos = yt_skip_ws(html, html_len, pos + 1u);
  if (pos >= html_len || html[pos] != '"') return 0;
  {
    char tmp[128];
    size_t i, n;
    if (!yt_read_json_str(html, html_len, pos, tmp, sizeof(tmp), 0)) return 0;
    n = yt_strlen(tmp);
    if (n < 16u || n + 1u > key_cap) return 0;
    for (i = 0u; i < n; ++i) {
      if (!yt_is_id_char(tmp[i])) return 0;
    }
    yt_copy(out_key, key_cap, tmp, n);
    return 1;
  }
}

int browser_youtube_build_innertube_request_ex(
    const char *video_id, const char *api_key,
    enum browser_youtube_client client,
    struct browser_youtube_innertube_req *out) {
  struct yt_buf ub, bb;
  if (!yt_valid_id(video_id) || !out) return -1;
  yt_zero(out, sizeof(*out));
  yb_init(&ub, out->url, sizeof(out->url));
  yb_str(&ub, "https://www.youtube.com/youtubei/v1/player?");
  if (api_key && api_key[0]) {
    yb_str(&ub, "key=");
    yb_str(&ub, api_key);
    yb_ch(&ub, '&');
  }
  yb_str(&ub, "prettyPrint=false");

  yb_init(&bb, out->body, sizeof(out->body));
  if (client == BROWSER_YT_CLIENT_IOS) {
    yt_copy(out->user_agent, sizeof(out->user_agent),
            "com.google.ios.youtube/20.10.4 (iPhone16,2; U; CPU iOS 18_3_2 "
            "like Mac OS X;)",
            77u);
    yt_copy(out->client_name_hdr, sizeof(out->client_name_hdr), "5", 1u);
    yt_copy(out->client_version_hdr, sizeof(out->client_version_hdr),
            "20.10.4", 7u);
    yb_str(&bb, "{\"context\":{\"client\":{\"clientName\":\"IOS\","
                "\"clientVersion\":\"20.10.4\",\"deviceMake\":\"Apple\","
                "\"deviceModel\":\"iPhone16,2\",\"hl\":\"pt\",\"gl\":\"BR\"}},"
                "\"videoId\":\"");
  } else {
    yt_copy(out->user_agent, sizeof(out->user_agent),
            "com.google.android.youtube/20.10.38 (Linux; U; Android 14) gzip",
            63u);
    yt_copy(out->client_name_hdr, sizeof(out->client_name_hdr), "3", 1u);
    yt_copy(out->client_version_hdr, sizeof(out->client_version_hdr),
            "20.10.38", 8u);
    yb_str(&bb, "{\"context\":{\"client\":{\"clientName\":\"ANDROID\","
                "\"clientVersion\":\"20.10.38\",\"androidSdkVersion\":34,"
                "\"hl\":\"pt\",\"gl\":\"BR\"}},\"videoId\":\"");
  }
  yb_str(&bb, video_id);
  yb_str(&bb, "\",\"contentCheckOk\":true,\"racyCheckOk\":true}");
  return (ub.len + 1u < ub.cap && bb.len + 1u < bb.cap) ? 0 : -1;
}

int browser_youtube_build_innertube_request(const char *video_id, char *url_out,
                                            size_t url_cap, char *body_out,
                                            size_t body_cap) {
  struct browser_youtube_innertube_req req;
  if (!url_out || !body_out) return -1;
  if (browser_youtube_build_innertube_request_ex(
          video_id, 0, BROWSER_YT_CLIENT_ANDROID, &req) != 0)
    return -1;
  if (yt_strlen(req.url) + 1u > url_cap ||
      yt_strlen(req.body) + 1u > body_cap)
    return -1;
  yt_copy(url_out, url_cap, req.url, yt_strlen(req.url));
  yt_copy(body_out, body_cap, req.body, yt_strlen(req.body));
  return 0;
}

/* Decode JSON string starting at quote src[pos]=='"'; advances *end_pos past closing '"'. */
static int yt_read_json_str(const char *src, size_t len, size_t pos,
                            char *out, size_t cap, size_t *end_pos) {
  size_t out_len = 0u;
  if (pos >= len || src[pos] != '"') return 0;
  pos++;
  if (out && cap > 0u) out[0] = '\0';
  while (pos < len) {
    char c = src[pos++];
    if (c == '"') {
      if (out && cap > 0u) out[out_len] = '\0';
      if (end_pos) *end_pos = pos;
      return 1;
    }
    if (c == '\\' && pos < len) {
      char e = src[pos++];
      if (e == '"' || e == '\\' || e == '/') {
        c = e;
      } else if (e == 'n' || e == 'r' || e == 't') {
        c = ' ';
      } else if (e == 'u' && pos + 4u <= len) {
        int h0 = yt_hexval(src[pos]), h1 = yt_hexval(src[pos + 1u]);
        int h2 = yt_hexval(src[pos + 2u]), h3 = yt_hexval(src[pos + 3u]);
        if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0) {
          uint32_t cp = ((uint32_t)h0 << 12) | ((uint32_t)h1 << 8) |
                        ((uint32_t)h2 << 4) | (uint32_t)h3;
          pos += 4u;
          if (cp >= 0x20u && cp <= 0x7Eu) c = (char)cp;
          else if (cp == 0xA0u) c = ' ';
          else continue;
        }
      }
    }
    if (out && out_len + 1u < cap) out[out_len++] = c;
  }
  return 0;
}

static size_t yt_skip_ws(const char *src, size_t len, size_t pos) {
  while (pos < len && (src[pos] == ' ' || src[pos] == '\t' ||
                       src[pos] == '\r' || src[pos] == '\n')) {
    pos++;
  }
  return pos;
}

/* Find matching closing brace/bracket from src[pos] == '{' or '['. */
static size_t yt_match_container(const char *src, size_t len, size_t pos) {
  char open, close;
  int depth = 0, in_str = 0;
  if (pos >= len) return len;
  open = src[pos];
  close = (open == '{') ? '}' : (open == '[') ? ']' : '\0';
  if (!close) return len;
  while (pos < len) {
    char c = src[pos++];
    if (in_str) {
      if (c == '\\' && pos < len) { pos++; continue; }
      if (c == '"') in_str = 0;
      continue;
    }
    if (c == '"') in_str = 1;
    else if (c == open) depth++;
    else if (c == close) {
      depth--;
      if (depth == 0) return pos;
    }
  }
  return len;
}

static int yt_find_json_str_field(const char *src, size_t start, size_t end,
                                  const char *key, char *out, size_t cap) {
  char pat[64];
  struct yt_buf pb;
  size_t pos;
  yb_init(&pb, pat, sizeof(pat));
  yb_ch(&pb, '"');
  yb_str(&pb, key);
  yb_ch(&pb, '"');
  pos = yt_find(src, end, start, pat);
  while (pos < end) {
    size_t p = yt_skip_ws(src, end, pos + pb.len);
    if (p < end && src[p] == ':') {
      p = yt_skip_ws(src, end, p + 1u);
      if (p < end && src[p] == '"') {
        return yt_read_json_str(src, end, p, out, cap, 0);
      }
    }
    pos = yt_find(src, end, pos + 1u, pat);
  }
  return 0;
}

static int yt_find_json_u32_field(const char *src, size_t start, size_t end,
                                  const char *key, uint32_t *out_val) {
  char pat[64];
  struct yt_buf pb;
  size_t pos;
  yb_init(&pb, pat, sizeof(pat));
  yb_ch(&pb, '"');
  yb_str(&pb, key);
  yb_ch(&pb, '"');
  pos = yt_find(src, end, start, pat);
  while (pos < end) {
    size_t p = yt_skip_ws(src, end, pos + pb.len);
    if (p < end && src[p] == ':') {
      uint32_t v = 0u;
      int any = 0;
      p = yt_skip_ws(src, end, p + 1u);
      if (p < end && src[p] == '"') p++;
      while (p < end && src[p] >= '0' && src[p] <= '9') {
        if (v < 400000000u) v = v * 10u + (uint32_t)(src[p] - '0');
        any = 1;
        p++;
      }
      if (any) {
        *out_val = v;
        return 1;
      }
    }
    pos = yt_find(src, end, pos + 1u, pat);
  }
  return 0;
}

static uint32_t yt_parse_u32_slice(const char *s, size_t len) {
  uint32_t v = 0u;
  size_t i;
  for (i = 0u; i < len && s[i] >= '0' && s[i] <= '9'; ++i) {
    if (v < 400000000u) v = v * 10u + (uint32_t)(s[i] - '0');
  }
  return v;
}

static void yt_parse_storyboard_spec(const char *spec,
                                     struct browser_youtube_video *out) {
  size_t slen = yt_strlen(spec);
  size_t pipe0 = 0u, pos, best_lvl = 0u;
  uint32_t best_cols = 0u, best_rows = 0u, best_cnt = 0u, best_ms = 2000u;
  char best_name[32], best_sigh[128];
  size_t lvl = 0u;

  best_name[0] = '\0';
  best_sigh[0] = '\0';
  while (pipe0 < slen && spec[pipe0] != '|') pipe0++;
  if (pipe0 == 0u || pipe0 >= slen) return;

  pos = pipe0 + 1u;
  while (pos < slen) {
    size_t seg_end = pos;
    const char *f_ptr[8];
    size_t f_len[8];
    size_t fc = 0u, p;
    while (seg_end < slen && spec[seg_end] != '|') seg_end++;
    p = pos;
    while (p <= seg_end && fc < 8u) {
      size_t q = p;
      while (q < seg_end && spec[q] != '#') q++;
      f_ptr[fc] = spec + p;
      f_len[fc] = q - p;
      fc++;
      if (q >= seg_end) break;
      p = q + 1u;
    }
    if (fc >= 8u) {
      uint32_t w = yt_parse_u32_slice(f_ptr[0], f_len[0]);
      uint32_t h = yt_parse_u32_slice(f_ptr[1], f_len[1]);
      uint32_t cnt = yt_parse_u32_slice(f_ptr[2], f_len[2]);
      uint32_t cols = yt_parse_u32_slice(f_ptr[3], f_len[3]);
      uint32_t rows = yt_parse_u32_slice(f_ptr[4], f_len[4]);
      uint32_t ms = yt_parse_u32_slice(f_ptr[5], f_len[5]);
      if (w > 0u && h > 0u && cols > 0u && rows > 0u && cnt > 0u &&
          w * cols <= 1024u && h * rows <= 1024u) {
        if (best_cnt == 0u || lvl <= 2u) {
          best_lvl = lvl;
          best_cols = cols;
          best_rows = rows;
          best_cnt = cnt;
          best_ms = (ms >= 200u && ms <= 10000u) ? ms : 1000u;
          yt_copy(best_name, sizeof(best_name), f_ptr[6], f_len[6]);
          yt_copy(best_sigh, sizeof(best_sigh), f_ptr[7], f_len[7]);
        }
      }
    }
    lvl++;
    if (seg_end >= slen) break;
    pos = seg_end + 1u;
  }

  if (best_cnt == 0u) return;
  {
    struct yt_buf ub;
    size_t i;
    int has_q = 0;
    yb_init(&ub, out->storyboard_url, sizeof(out->storyboard_url));
    for (i = 0u; i < pipe0; ++i) {
      if (spec[i] == '?') has_q = 1;
      if (spec[i] == '$' && i + 1u < pipe0 && spec[i + 1u] == 'L') {
        yb_u32(&ub, (uint32_t)best_lvl);
        i++;
      } else if (spec[i] == '$' && i + 1u < pipe0 && spec[i + 1u] == 'N') {
        size_t k;
        if (best_name[0] == '\0') {
          yb_str(&ub, "M0");
        } else {
          for (k = 0u; best_name[k]; ++k) {
            if (best_name[k] == '$' && best_name[k + 1u] == 'M') {
              yb_ch(&ub, '0');
              k++;
            } else {
              yb_ch(&ub, best_name[k]);
            }
          }
        }
        i++;
      } else {
        yb_ch(&ub, spec[i]);
      }
    }
    if (best_sigh[0] != '\0') {
      yb_ch(&ub, has_q ? '&' : '?');
      yb_str(&ub, "sigh=");
      yb_str(&ub, best_sigh);
    }
  }
  out->sb_cols = best_cols;
  out->sb_rows = best_rows;
  out->sb_count = (best_cnt > best_cols * best_rows) ? (best_cols * best_rows) : best_cnt;
  out->sb_interval_ms = best_ms;
  out->has_storyboard = (out->storyboard_url[0] != '\0') ? 1 : 0;
}

static void yt_parse_formats_array(const char *src, size_t start, size_t end,
                                   int is_adaptive,
                                   struct browser_youtube_video *out) {
  size_t pos = start;
  int have_progressive = out->has_direct_mp4 && !out->video_is_adaptive;
  int have_itag18 = (out->video_itag == 18u);
  int have_itag140 = (out->audio_itag == 140u);
  while (pos < end) {
    size_t obj_start = yt_find(src, end, pos, "{");
    size_t obj_end;
    uint32_t itag = 0u, width = 0u, height = 0u;
    char mime[128], url[BROWSER_YT_URL_MAX];
    size_t mlen;
    if (obj_start >= end) break;
    obj_end = yt_match_container(src, end, obj_start);
    if (obj_end <= obj_start) break;

    mime[0] = '\0';
    url[0] = '\0';
    (void)yt_find_json_u32_field(src, obj_start, obj_end, "itag", &itag);
    (void)yt_find_json_u32_field(src, obj_start, obj_end, "width", &width);
    (void)yt_find_json_u32_field(src, obj_start, obj_end, "height", &height);
    (void)yt_find_json_str_field(src, obj_start, obj_end, "mimeType", mime,
                                 sizeof(mime));
    mlen = yt_strlen(mime);
    if (yt_find_json_str_field(src, obj_start, obj_end, "url", url,
                               sizeof(url)) &&
        yt_prefix_ci(url, "https://")) {
      int is_video_mp4 = (itag == 18u || itag == 22u ||
                          yt_find(mime, mlen, 0u, "video/mp4") < mlen);
      int is_avc = (itag == 18u || itag == 22u ||
                    yt_find(mime, mlen, 0u, "avc1") < mlen);
      int is_audio_mp4 = (itag == 140u || itag == 139u ||
                          yt_find(mime, mlen, 0u, "audio/mp4") < mlen);
      if (is_video_mp4 && is_avc) {
        int take = 0;
        if (!is_adaptive) {
          if (!have_progressive || (itag == 18u && !have_itag18)) take = 1;
        } else if (!have_progressive) {
          if (!out->has_direct_mp4) {
            take = 1;
          } else if (width > 0u && width <= 640u &&
                     (out->video_width == 0u || out->video_width > 640u ||
                      width > out->video_width)) {
            take = 1;
          } else if (width > 0u && out->video_width > 640u &&
                     width < out->video_width) {
            take = 1;
          }
        }
        if (take) {
          yt_copy(out->mp4_url, sizeof(out->mp4_url), url, yt_strlen(url));
          out->video_width = width;
          out->video_height = height;
          out->video_itag = itag;
          out->video_is_adaptive = is_adaptive;
          out->has_direct_mp4 = 1;
          if (!is_adaptive) have_progressive = 1;
          if (itag == 18u) have_itag18 = 1;
        }
      } else if (is_audio_mp4 &&
                 (!out->has_audio || (itag == 140u && !have_itag140))) {
        yt_copy(out->audio_url, sizeof(out->audio_url), url, yt_strlen(url));
        out->audio_itag = itag;
        out->has_audio = 1;
        if (itag == 140u) have_itag140 = 1;
      }
    } else if (yt_find(src, obj_end, obj_start, "\"signatureCipher\"") < obj_end ||
               yt_find(src, obj_end, obj_start, "\"cipher\"") < obj_end) {
      out->has_cipher_only = 1;
    }
    pos = obj_end;
  }
}

static size_t yt_find_json_root(const char *src, size_t len, const char *marker) {
  size_t p = yt_skip_ws(src, len, 0u);
  if (p < len && src[p] == '{') return p;
  p = yt_find(src, len, 0u, marker);
  if (p >= len) return len;
  p = yt_find(src, len, p + yt_strlen(marker), "{");
  return p;
}

int browser_youtube_parse_player_json(const char *src, size_t src_len,
                                      struct browser_youtube_video *out) {
  size_t root, root_end, sec;
  if (!src || src_len == 0u || !out) return -1;
  yt_zero(out, sizeof(*out));
  root = yt_find_json_root(src, src_len, "ytInitialPlayerResponse");
  if (root >= src_len) return -1;
  root_end = yt_match_container(src, src_len, root);
  if (root_end > src_len) root_end = src_len;

  sec = yt_find(src, root_end, root, "\"playabilityStatus\"");
  if (sec < root_end) {
    size_t ob = yt_find(src, root_end, sec, "{");
    size_t oe = yt_match_container(src, root_end, ob);
    if (ob < root_end) {
      (void)yt_find_json_str_field(src, ob, oe, "status",
                                   out->playability_status,
                                   sizeof(out->playability_status));
    }
  }

  sec = yt_find(src, root_end, root, "\"videoDetails\"");
  if (sec < root_end) {
    size_t ob = yt_find(src, root_end, sec, "{");
    size_t oe = yt_match_container(src, root_end, ob);
    if (ob < root_end) {
      (void)yt_find_json_str_field(src, ob, oe, "videoId", out->video_id,
                                   sizeof(out->video_id));
      (void)yt_find_json_str_field(src, ob, oe, "title", out->title,
                                   sizeof(out->title));
      (void)yt_find_json_str_field(src, ob, oe, "author", out->author,
                                   sizeof(out->author));
      (void)yt_find_json_str_field(src, ob, oe, "viewCount", out->view_count,
                                   sizeof(out->view_count));
      (void)yt_find_json_u32_field(src, ob, oe, "lengthSeconds",
                                   &out->length_seconds);
    }
  }

  if (yt_valid_id(out->video_id)) {
    struct yt_buf pb;
    yb_init(&pb, out->poster_url, sizeof(out->poster_url));
    yb_str(&pb, "https://i.ytimg.com/vi/");
    yb_str(&pb, out->video_id);
    yb_str(&pb, "/hqdefault.jpg");
  }

  sec = yt_find(src, root_end, root, "\"streamingData\"");
  if (sec < root_end) {
    size_t sd_b = yt_find(src, root_end, sec, "{");
    size_t sd_e = yt_match_container(src, root_end, sd_b);
    size_t fmts = yt_find(src, sd_e, sd_b, "\"formats\"");
    if (fmts < sd_e) {
      size_t ab = yt_find(src, sd_e, fmts, "[");
      size_t ae = yt_match_container(src, sd_e, ab);
      if (ab < sd_e) yt_parse_formats_array(src, ab + 1u, ae, 0, out);
    }
    if (!out->has_direct_mp4 || !out->has_audio) {
      size_t afmts = yt_find(src, sd_e, sd_b, "\"adaptiveFormats\"");
      if (afmts < sd_e) {
        size_t ab = yt_find(src, sd_e, afmts, "[");
        size_t ae = yt_match_container(src, sd_e, ab);
        if (ab < sd_e) yt_parse_formats_array(src, ab + 1u, ae, 1, out);
      }
    }
  }

  sec = yt_find(src, root_end, root, "\"playerStoryboardSpecRenderer\"");
  if (sec < root_end) {
    size_t ob = yt_find(src, root_end, sec, "{");
    size_t oe = yt_match_container(src, root_end, ob);
    if (ob < root_end &&
        yt_find_json_str_field(src, ob, oe, "spec", out->storyboard_spec,
                               sizeof(out->storyboard_spec))) {
      yt_parse_storyboard_spec(out->storyboard_spec, out);
    }
  }

  if (out->has_direct_mp4) out->has_cipher_only = 0;
  return (out->video_id[0] != '\0' || out->title[0] != '\0') ? 0 : -1;
}

static int yt_extract_text_obj(const char *src, size_t start, size_t end,
                               const char *field, char *out, size_t cap) {
  char pat[64];
  struct yt_buf pb;
  size_t fpos, ob, oe;
  yb_init(&pb, pat, sizeof(pat));
  yb_ch(&pb, '"');
  yb_str(&pb, field);
  yb_ch(&pb, '"');
  fpos = yt_find(src, end, start, pat);
  if (fpos >= end) return 0;
  ob = yt_find(src, end, fpos + pb.len, "{");
  if (ob >= end) return 0;
  oe = yt_match_container(src, end, ob);
  if (yt_find_json_str_field(src, ob, oe, "simpleText", out, cap)) return 1;
  return yt_find_json_str_field(src, ob, oe, "text", out, cap);
}

static int yt_item_seen(const struct browser_youtube_item *items, size_t cnt,
                        const char *vid) {
  size_t i;
  for (i = 0u; i < cnt; ++i) {
    if (yt_eq(items[i].video_id, vid)) return 1;
  }
  return 0;
}

static void yt_collect_renderers(const char *src, size_t start, size_t end,
                                 const char *tag,
                                 struct browser_youtube_item *items,
                                 size_t max_items, size_t *count) {
  size_t pos = start;
  size_t tlen = yt_strlen(tag);
  while (pos < end && *count < max_items) {
    size_t hit = yt_find(src, end, pos, tag);
    size_t ob, oe;
    struct browser_youtube_item it;
    if (hit >= end) break;
    ob = yt_find(src, end, hit + tlen, "{");
    if (ob >= end) break;
    oe = yt_match_container(src, end, ob);
    if (oe <= ob) break;
    yt_zero(&it, sizeof(it));
    if (yt_find_json_str_field(src, ob, oe, "videoId", it.video_id,
                               sizeof(it.video_id)) &&
        yt_valid_id(it.video_id) && !yt_item_seen(items, *count, it.video_id)) {
      (void)yt_extract_text_obj(src, ob, oe, "title", it.title, sizeof(it.title));
      if (!yt_extract_text_obj(src, ob, oe, "ownerText", it.channel, sizeof(it.channel))) {
        if (!yt_extract_text_obj(src, ob, oe, "longBylineText", it.channel, sizeof(it.channel))) {
          (void)yt_extract_text_obj(src, ob, oe, "shortBylineText", it.channel, sizeof(it.channel));
        }
      }
      (void)yt_extract_text_obj(src, ob, oe, "lengthText", it.duration, sizeof(it.duration));
      if (it.title[0] != '\0') {
        struct yt_buf tb;
        yb_init(&tb, it.thumbnail_url, sizeof(it.thumbnail_url));
        yb_str(&tb, "https://i.ytimg.com/vi/");
        yb_str(&tb, it.video_id);
        yb_str(&tb, "/mqdefault.jpg");
        items[(*count)++] = it;
      }
    }
    pos = oe;
  }
}

int browser_youtube_parse_search_html(const char *html, size_t html_len,
                                      struct browser_youtube_item *items,
                                      size_t max_items, size_t *out_count) {
  size_t root, root_end, cnt = 0u;
  if (!html || !items || !out_count || max_items == 0u) return -1;
  *out_count = 0u;
  root = yt_find_json_root(html, html_len, "ytInitialData");
  if (root >= html_len) return -1;
  root_end = yt_match_container(html, html_len, root);
  if (root_end > html_len) root_end = html_len;
  yt_collect_renderers(html, root, root_end, "\"videoRenderer\"", items,
                       max_items, &cnt);
  if (cnt < max_items) {
    yt_collect_renderers(html, root, root_end, "\"compactVideoRenderer\"",
                         items, max_items, &cnt);
  }
  *out_count = cnt;
  return 0;
}
