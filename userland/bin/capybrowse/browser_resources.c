/* Pure, allocation-free resource discovery for static HTML documents. */
#include "browser_resources.h"

#include <string.h>

static int slice_eq_ci(const char *s, size_t len, const char *lit) {
  size_t i;
  for (i = 0u; i < len && lit[i] != '\0'; ++i) {
    char a = s[i];
    char b = lit[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    if (a != b) return 0;
  }
  return i == len && lit[i] == '\0';
}

static int rel_has_stylesheet(const char *s, size_t len) {
  size_t p = 0u;
  while (p < len) {
    size_t start;
    while (p < len && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' ||
                       s[p] == '\n' || s[p] == '\f'))
      ++p;
    start = p;
    while (p < len && s[p] != ' ' && s[p] != '\t' && s[p] != '\r' &&
           s[p] != '\n' && s[p] != '\f')
      ++p;
    if (p > start && slice_eq_ci(s + start, p - start, "stylesheet")) return 1;
  }
  return 0;
}

static void css_append(struct browser_resources *out, const char *s,
                       size_t len) {
  size_t room;
  if (len == 0u) return;
  room = BROWSER_RESOURCES_CSS_MAX - out->inline_css_len;
  if (len > room) {
    len = room;
    out->truncated = 1;
  }
  if (len > 0u) {
    memcpy(out->inline_css + out->inline_css_len, s, len);
    out->inline_css_len += len;
  }
  if (out->inline_css_len < BROWSER_RESOURCES_CSS_MAX) {
    out->inline_css[out->inline_css_len++] = '\n';
  } else {
    out->truncated = 1;
  }
}

static int url_duplicate(const struct browser_resources *out,
                         const char *url) {
  size_t i;
  for (i = 0u; i < out->stylesheet_count; ++i) {
    if (strcmp(out->stylesheet_urls[i], url) == 0) return 1;
  }
  return 0;
}

int browser_resources_discover(const struct capy_dom_doc *dom,
                               const char *base_url,
                               struct browser_resources *out) {
  size_t i;
  if (out == NULL) return -1;
  memset(out, 0, sizeof(*out));
  if (dom == NULL) return -1;

  for (i = 0u; i < dom->node_count; ++i) {
    const struct capy_dom_node *node = &dom->nodes[i];
    if (capy_dom_in_template(dom, i)) continue;
    if (node->type == CAPY_DOM_TEXT && node->parent < dom->node_count &&
        strcmp(dom->nodes[node->parent].name, "style") == 0) {
      if (node->text_off <= dom->string_len &&
          node->text_len <= dom->string_len - node->text_off) {
        css_append(out, dom->strings + node->text_off, node->text_len);
      } else {
        out->truncated = 1;
      }
      continue;
    }

    if (node->type == CAPY_DOM_ELEMENT && strcmp(node->name, "link") == 0) {
      size_t rel_off, rel_len, href_off, href_len;
      char href[CAPY_URL_MAX_LEN + 1u];
      char resolved[BROWSER_RESOURCES_URL_MAX];
      struct capy_url parsed;
      if (!capy_dom_find_attr(dom, node, "rel", &rel_off, &rel_len) ||
          rel_off > dom->string_len || rel_len > dom->string_len - rel_off ||
          !rel_has_stylesheet(dom->strings + rel_off, rel_len))
        continue;
      if (!capy_dom_find_attr(dom, node, "href", &href_off, &href_len) ||
          href_len == 0u || href_len > CAPY_URL_MAX_LEN ||
          href_off > dom->string_len || href_len > dom->string_len - href_off)
        continue;
      memcpy(href, dom->strings + href_off, href_len);
      href[href_len] = '\0';
      if (capy_url_parse(href, base_url, &parsed, NULL) != CAPY_URL_OK ||
          (!slice_eq_ci(parsed.scheme, strlen(parsed.scheme), "http") &&
           !slice_eq_ci(parsed.scheme, strlen(parsed.scheme), "https")) ||
          capy_url_serialize(&parsed, resolved, sizeof(resolved)) < 0)
        continue;
      if (url_duplicate(out, resolved)) continue;
      if (out->stylesheet_count >= BROWSER_RESOURCES_MAX_STYLESHEETS) {
        out->truncated = 1;
        continue;
      }
      memcpy(out->stylesheet_urls[out->stylesheet_count], resolved,
             strlen(resolved) + 1u);
      out->stylesheet_count++;
      continue;
    }

    if (node->type == CAPY_DOM_ELEMENT && strcmp(node->name, "script") == 0) {
      size_t src_off, src_len, t_off = 0u, t_len = 0u, s;
      char src[CAPY_URL_MAX_LEN + 1u];
      char resolved[BROWSER_RESOURCES_URL_MAX];
      struct capy_url parsed;
      int dup = 0;
      /* P15: never queue <script type="module"> into the classic script list. */
      if (capy_dom_find_attr(dom, node, "type", &t_off, &t_len) &&
          t_off <= dom->string_len && t_len <= dom->string_len - t_off &&
          slice_eq_ci(dom->strings + t_off, t_len, "module"))
        continue;
      if (!capy_dom_find_attr(dom, node, "src", &src_off, &src_len) ||
          src_len == 0u || src_len > CAPY_URL_MAX_LEN ||
          src_off > dom->string_len || src_len > dom->string_len - src_off)
        continue;
      memcpy(src, dom->strings + src_off, src_len);
      src[src_len] = '\0';
      if (capy_url_parse(src, base_url, &parsed, NULL) != CAPY_URL_OK ||
          (!slice_eq_ci(parsed.scheme, strlen(parsed.scheme), "http") &&
           !slice_eq_ci(parsed.scheme, strlen(parsed.scheme), "https")) ||
          capy_url_serialize(&parsed, resolved, sizeof(resolved)) < 0)
        continue;
      for (s = 0u; s < out->script_count; ++s) {
        if (strcmp(out->script_urls[s], resolved) == 0) { dup = 1; break; }
      }
      if (dup) continue;
      if (out->script_count >= BROWSER_RESOURCES_MAX_SCRIPTS) {
        out->truncated = 1;
        continue;
      }
      memcpy(out->script_urls[out->script_count], resolved,
             strlen(resolved) + 1u);
      out->script_count++;
    }
  }
  return 0;
}

void browser_res_queue_init(struct browser_res_queue *q, uint32_t nav_gen) {
  if (!q) return;
  memset(q, 0, sizeof(*q));
  q->active_nav_gen = nav_gen;
}

int browser_res_queue_enqueue(struct browser_res_queue *q,
                              enum browser_res_prio prio,
                              uint32_t nav_gen,
                              const char *url) {
  size_t i, len;
  if (!q || !url || !url[0]) return -1;
  len = strlen(url);
  if (len >= BROWSER_RESOURCES_URL_MAX) return -1;
  for (i = 0u; i < q->count; ++i) {
    if (q->items[i].nav_gen == nav_gen &&
        q->items[i].prio == (uint8_t)prio &&
        q->items[i].state != BROWSER_RES_CANCELED &&
        strcmp(q->items[i].url, url) == 0) {
      return 0; /* deduplicated */
    }
  }
  if (q->count >= BROWSER_RES_QUEUE_MAX) {
    q->truncated = 1;
    return -1;
  }
  memcpy(q->items[q->count].url, url, len + 1u);
  q->items[q->count].nav_gen = nav_gen;
  q->items[q->count].order = (uint16_t)q->count;
  q->items[q->count].prio = (uint8_t)prio;
  q->items[q->count].state = BROWSER_RES_QUEUED;
  q->count++;
  return 1;
}

int browser_res_queue_build(struct browser_res_queue *q,
                            const struct browser_resources *res,
                            uint32_t nav_gen) {
  size_t i;
  if (!q || !res) return -1;
  browser_res_queue_init(q, nav_gen);
  for (i = 0u; i < res->stylesheet_count; ++i) {
    (void)browser_res_queue_enqueue(q, BROWSER_RES_PRIO_CSS, nav_gen,
                                    res->stylesheet_urls[i]);
  }
  for (i = 0u; i < res->script_count; ++i) {
    (void)browser_res_queue_enqueue(q, BROWSER_RES_PRIO_SCRIPT, nav_gen,
                                    res->script_urls[i]);
  }
  return 0;
}

int browser_res_queue_next(struct browser_res_queue *q, uint32_t active_nav_gen) {
  int best = -1;
  size_t i;
  if (!q) return -1;
  for (i = 0u; i < q->count; ++i) {
    struct browser_res_item *it = &q->items[i];
    if (it->state != BROWSER_RES_QUEUED || it->nav_gen != active_nav_gen) {
      continue;
    }
    if (best < 0 ||
        it->prio < q->items[best].prio ||
        (it->prio == q->items[best].prio && it->order < q->items[best].order)) {
      best = (int)i;
    }
  }
  if (best >= 0) q->items[best].state = BROWSER_RES_IN_FLIGHT;
  return best;
}

int browser_res_queue_complete(struct browser_res_queue *q, int idx,
                               uint32_t item_nav_gen, uint32_t active_nav_gen) {
  if (!q || idx < 0 || (size_t)idx >= q->count) return -1;
  if (item_nav_gen != active_nav_gen || active_nav_gen != q->active_nav_gen) {
    return -1;
  }
  if (q->items[idx].nav_gen != item_nav_gen ||
      q->items[idx].state == BROWSER_RES_CANCELED) {
    return -1;
  }
  q->items[idx].state = BROWSER_RES_DONE;
  return 0;
}

uint32_t browser_res_queue_cancel_stale(struct browser_res_queue *q,
                                        uint32_t active_nav_gen) {
  uint32_t n = 0u;
  size_t i;
  if (!q) return 0u;
  q->active_nav_gen = active_nav_gen;
  for (i = 0u; i < q->count; ++i) {
    if (q->items[i].nav_gen != active_nav_gen &&
        q->items[i].state != BROWSER_RES_CANCELED &&
        q->items[i].state != BROWSER_RES_DONE) {
      q->items[i].state = BROWSER_RES_CANCELED;
      n++;
    }
  }
  q->canceled_count += n;
  return n;
}
