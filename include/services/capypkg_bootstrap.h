#ifndef SERVICES_CAPYPKG_BOOTSTRAP_H
#define SERVICES_CAPYPKG_BOOTSTRAP_H

/*
 * services/capypkg_bootstrap.h
 *
 * Bridge between the install-profile (`services/install_profile.h`)
 * and the package adapter (`services/capypkg.h`).
 *
 * `capypkg_bootstrap_run` reads `/system/install/profile.ini`,
 * registers the configured repository (idempotent), refreshes the
 * catalog and installs every available package (or the
 * `bootstrap_install` subset for profile=custom).
 *
 * Designed to be safe to call repeatedly:
 *   - first successful run writes the marker file
 *     `/system/install/bootstrap.done`; subsequent calls without
 *     `force=1` short-circuit only when that path is a file;
 *   - profile read, network/HTTP/package errors do NOT write the
 *     marker, so retries on the next service poll can recover
 *     transient failures;
 *   - per-package failures are counted after the sweep and reported as
 *     INSTALL_PROFILE_ERR_STORAGE so the failed module is retried.
 *   - marker update failures (remove/create/open/write) are also
 *     reported as INSTALL_PROFILE_ERR_STORAGE; without the marker file
 *     the bootstrap is not considered complete.
 *
 * Both the shell command `pkg-bootstrap` and the kernel
 * auto-bootstrap hook from `kernel_service_poll_capypkg` are
 * thin wrappers around this entry point.
 *
 * Returns one of the `install_profile_result` values:
 *   - INSTALL_PROFILE_OK                  bootstrap complete (marker file written)
 *   - INSTALL_PROFILE_ERR_NOT_READY       adapter not initialised
 *   - INSTALL_PROFILE_ERR_DENIED/PARSE    profile.ini rejected
 *   - INSTALL_PROFILE_ERR_MISSING_FIELD   profile=full/custom missing fields
 *   - INSTALL_PROFILE_ERR_STORAGE         profile read/repo add/fetch/install/
 *                                         marker update failed; retry on next poll
 */

#include "services/install_profile.h"

/* Progress event types emitted by capypkg_bootstrap_run_with_progress.
 * Stable enum: never renumber; UI consumers (first-boot wizard,
 * `capy module` command, future GUI installer) switch on these.
 *
 * The *_FAIL variants for REPO_REGISTER and INDEX_FETCH are emitted
 * RIGHT BEFORE the function returns INSTALL_PROFILE_ERR_STORAGE for
 * that stage, so consumers can render a stage-specific diagnostic
 * (e.g. "[modules] index fetch failed: tls handshake failed") without
 * having to overload the SWEEP_DONE event. `rc` carries the
 * underlying capypkg_result for these events. */
enum capypkg_bootstrap_event {
    CAPYPKG_BOOTSTRAP_EVENT_REPO_REGISTER       = 1,  /* attempting repo add  */
    CAPYPKG_BOOTSTRAP_EVENT_INDEX_FETCH         = 2,  /* downloading index    */
    CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_BEGIN       = 3,  /* install starting     */
    CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_OK          = 4,  /* install completed    */
    CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_FAIL        = 5,  /* install failed       */
    CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_SKIP        = 6,  /* skipped (custom)     */
    CAPYPKG_BOOTSTRAP_EVENT_SWEEP_DONE          = 7,  /* all packages handled */
    CAPYPKG_BOOTSTRAP_EVENT_REPO_REGISTER_FAIL  = 8,  /* repo add returned err */
    CAPYPKG_BOOTSTRAP_EVENT_INDEX_FETCH_FAIL    = 9,  /* index fetch failed   */
    /* A package install failed with a retryable error and the bootstrap
     * is about to retry it in place (before moving on / counting it as
     * failed). `rc` carries the failure that triggered the retry;
     * `index`/`total` keep the package counters. Independent of the
     * wizard's coarser sweep-level retry. */
    CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_RETRY       = 10,
    /* One event per planned package, in installation order and before any
     * PACKAGE_BEGIN event. Includes dependencies selected by the planner. */
    CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_QUEUED      = 11
};

/* Progress callback. `name` is NUL-terminated and points into
 * caller-owned memory; do not store the pointer past the callback
 * return. `index`/`total` are 1-based package counters; both 0 for
 * REPO_REGISTER, INDEX_FETCH, and *_FAIL events. `rc` carries the underlying
 * capypkg result code (CAPYPKG_OK, CAPYPKG_ERR_*) for FAIL events;
 * zero otherwise. `ctx` is opaque user data passed in unchanged. */
typedef void (*capypkg_bootstrap_progress_fn)(
    enum capypkg_bootstrap_event event,
    const char *name,
    int index,
    int total,
    int rc,
    void *ctx);

/* Legacy/silent entry point. Equivalent to passing NULL progress. */
int capypkg_bootstrap_run(int force, int *out_installed, int *out_failed);

/* Progress-aware entry point used by the first-boot wizard and the
 * `capy module` shell command. Behaviour is otherwise identical to
 * capypkg_bootstrap_run: idempotent, marker-driven, retryable on
 * per-package errors. Pass NULL progress to disable callbacks. */
int capypkg_bootstrap_run_with_progress(
    int force,
    int *out_installed,
    int *out_failed,
    capypkg_bootstrap_progress_fn progress,
    void *ctx);

struct capypkg_fetch_observer;
int capypkg_bootstrap_pending(void);
int capypkg_bootstrap_clear_marker(void);
int capypkg_bootstrap_run_observed(int force, int *out_installed, int *out_failed,
                                   capypkg_bootstrap_progress_fn progress, void *ctx,
                                   const struct capypkg_fetch_observer *observer);

#endif /* SERVICES_CAPYPKG_BOOTSTRAP_H */
