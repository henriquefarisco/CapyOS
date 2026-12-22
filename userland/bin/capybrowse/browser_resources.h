/* Static document resource discovery and priority/cancellation queue. */
#ifndef CAPYOS_BROWSER_RESOURCES_H
#define CAPYOS_BROWSER_RESOURCES_H

#include <stddef.h>
#include <stdint.h>

#include "dom.h"
#include "url_parse.h"

#define BROWSER_RESOURCES_MAX_STYLESHEETS 64u
#define BROWSER_RESOURCES_MAX_SCRIPTS     64u
#define BROWSER_RESOURCES_CSS_MAX         1048576u
#define BROWSER_RESOURCES_URL_MAX         (CAPY_URL_MAX_LEN + 1u)
#define BROWSER_RES_QUEUE_MAX             160u

enum browser_res_prio {
  BROWSER_RES_PRIO_CSS = 0,
  BROWSER_RES_PRIO_SCRIPT = 1,
  BROWSER_RES_PRIO_IMAGE = 2
};

enum browser_res_state {
  BROWSER_RES_QUEUED = 0,
  BROWSER_RES_IN_FLIGHT = 1,
  BROWSER_RES_DONE = 2,
  BROWSER_RES_CANCELED = 3
};

struct browser_resources {
  char inline_css[BROWSER_RESOURCES_CSS_MAX];
  size_t inline_css_len;
  char stylesheet_urls[BROWSER_RESOURCES_MAX_STYLESHEETS]
                      [BROWSER_RESOURCES_URL_MAX];
  size_t stylesheet_count;
  char script_urls[BROWSER_RESOURCES_MAX_SCRIPTS][BROWSER_RESOURCES_URL_MAX];
  size_t script_count;
  int truncated;
};

struct browser_res_item {
  char url[BROWSER_RESOURCES_URL_MAX];
  uint32_t nav_gen;
  uint16_t order;
  uint8_t prio;
  uint8_t state;
};

struct browser_res_queue {
  struct browser_res_item items[BROWSER_RES_QUEUE_MAX];
  size_t count;
  uint32_t active_nav_gen;
  uint32_t canceled_count;
  int truncated;
};

/* Discover inline <style> bytes and absolute HTTP(S) stylesheet/script URLs
 * from an already parsed DOM. Caller-owned (never allocate on 64 KiB stack). */
int browser_resources_discover(const struct capy_dom_doc *dom,
                               const char *base_url,
                               struct browser_resources *out);

/* Build/reset a priority queue for navigation generation `nav_gen`. */
void browser_res_queue_init(struct browser_res_queue *q, uint32_t nav_gen);
int browser_res_queue_enqueue(struct browser_res_queue *q,
                              enum browser_res_prio prio,
                              uint32_t nav_gen,
                              const char *url);
int browser_res_queue_build(struct browser_res_queue *q,
                            const struct browser_resources *res,
                            uint32_t nav_gen);
/* Returns index of highest-priority QUEUED item (CSS -> SCRIPT in order -> IMAGE),
 * marking it IN_FLIGHT, or -1 if none remain. */
int browser_res_queue_next(struct browser_res_queue *q, uint32_t active_nav_gen);
/* Complete an item only if it matches `active_nav_gen` and is not canceled.
 * Returns 0 on commit, -1 if stale/canceled (never mutates the new document). */
int browser_res_queue_complete(struct browser_res_queue *q, int idx,
                               uint32_t item_nav_gen, uint32_t active_nav_gen);
/* Cancel every item whose nav_gen != active_nav_gen (A -> B navigation). */
uint32_t browser_res_queue_cancel_stale(struct browser_res_queue *q,
                                        uint32_t active_nav_gen);

#endif /* CAPYOS_BROWSER_RESOURCES_H */
