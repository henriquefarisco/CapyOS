/*
 * userland/bin/capybrowse/browser_iframe_sandbox.h
 *
 * P16b-1 (Etapa 16B): Generic iframe sandbox flag parser & cross-origin
 * postMessage delivery policy (HTML Standard §4.8.5 & §9.4.3).
 * Pure freestanding C11; zero dynamic allocation.
 */
#ifndef CAPYOS_BROWSER_IFRAME_SANDBOX_H
#define CAPYOS_BROWSER_IFRAME_SANDBOX_H

#include <stddef.h>
#include <stdint.h>

#define CAPY_SBX_PRESENT          (1u << 0)
#define CAPY_SBX_ALLOW_SCRIPTS    (1u << 1)
#define CAPY_SBX_ALLOW_SAME_ORIG  (1u << 2)
#define CAPY_SBX_ALLOW_FORMS      (1u << 3)
#define CAPY_SBX_ALLOW_POPUPS     (1u << 4)
#define CAPY_SBX_ALLOW_TOP_NAV    (1u << 5)
#define CAPY_SBX_ALLOW_DOWNLOADS  (1u << 6)
#define CAPY_SBX_ALLOW_MODALS     (1u << 7)

#define CAPY_PM_MAX_QUEUE         16u
#define CAPY_PM_ORIGIN_MAX        128u
#define CAPY_PM_DATA_MAX          512u

struct capy_post_message {
  char source_origin[CAPY_PM_ORIGIN_MAX];
  char target_origin[CAPY_PM_ORIGIN_MAX];
  char data[CAPY_PM_DATA_MAX];
  uint32_t target_frame_id;
};

struct capy_pm_queue {
  struct capy_post_message items[CAPY_PM_MAX_QUEUE];
  size_t head;
  size_t tail;
  size_t count;
};

/* Parse HTML `sandbox` attribute tokens (case-insensitive, space-separated).
 * `has_attr == 0` returns 0 (unrestricted). `has_attr == 1` with empty string
 * returns CAPY_SBX_PRESENT (maximum restriction). Unknown tokens are ignored. */
uint32_t browser_sandbox_parse(int has_attr, const char *attr_val);

/* Effective origin string for a frame: "null" when sandboxed without
 * `allow-same-origin` (opaque origin per HTML spec). Returns 0 on success. */
int browser_sandbox_effective_origin(uint32_t sbx_flags,
                                     const char *doc_origin,
                                     char *out_origin, size_t out_cap);

int browser_sandbox_allows_script(uint32_t sbx_flags);
int browser_sandbox_allows_form(uint32_t sbx_flags);
int browser_sandbox_allows_top_nav(uint32_t sbx_flags);
int browser_sandbox_allows_download(uint32_t sbx_flags);

/* Check whether postMessage targetOrigin permits delivery to receiver_origin.
 * `target_origin == "*"` allows any non-opaque/opaque receiver; otherwise
 * requires exact case-insensitive origin match and rejects opaque "null" unless
 * `target_origin` is "*" (HTML spec: postMessage never matches "null"). */
int browser_pm_origin_matches(const char *target_origin,
                              const char *receiver_origin);

void browser_pm_queue_init(struct capy_pm_queue *q);

/* Enqueue message iff target_origin matches receiver_origin and queue has space.
 * Returns 0 if queued, -1 if blocked by origin mismatch or invalid args,
 * -2 if queue full (backpressure). */
int browser_pm_post(struct capy_pm_queue *q, uint32_t target_frame_id,
                    const char *source_origin, const char *target_origin,
                    const char *receiver_origin, const char *data);

int browser_pm_dequeue(struct capy_pm_queue *q, struct capy_post_message *out);

#endif /* CAPYOS_BROWSER_IFRAME_SANDBOX_H */
