#ifndef CONFIG_FIRST_BOOT_MODULES_PROGRESS_H
#define CONFIG_FIRST_BOOT_MODULES_PROGRESS_H

/*
 * src/config/internal/modules_progress.h
 *
 * Shared contract between the first-boot module-install wizard
 * (modules.c: selection menu + profile.ini writer + install/retry
 * orchestration) and its live status-bar renderer (modules_progress.c).
 * Split out so neither translation unit exceeds the 900-line
 * source-layout ceiling.
 */

#include "first_boot_internal.h"

#include "services/capyai_model_store.h"
#include "services/capypkg.h"
#include "services/capypkg_bootstrap.h"

#include <stdint.h>

/* PT-default localized string picker shared by the module-selection
 * wizard and its status-bar renderer. */
static inline const char *L(const char *language, const char *pt,
                            const char *en, const char *es) {
    if (strings_equal(language, "en")) return en;
    if (strings_equal(language, "es")) return es;
    return pt;
}

struct modules_transfer;
struct modules_display;

struct modules_ui_state {
    const char *language;
    struct modules_transfer *items;
    struct modules_display *display;
    size_t count, capacity, total;
    size_t completed, failed;
    size_t page;
    int browse, model;
    uint64_t last_draw_us, sample_us, sample_bytes, rate;
    unsigned active, workers;
    char status[128];
};

void modules_reset_progress(struct modules_ui_state *st, int model);
void modules_close_progress(struct modules_ui_state *st);
void modules_invalidate_progress(struct modules_ui_state *st);
void modules_force_render(struct modules_ui_state *st);
void modules_pool_sample(void *ctx, uint64_t received, unsigned active, unsigned workers);
void modules_model_progress(size_t verified, size_t total, void *ctx);
void modules_install_observer(const char *name, enum capypkg_install_phase phase,
                              uint64_t cur, uint64_t total, void *ctx);

/* capypkg bootstrap coarse-event callback
 * (capypkg_bootstrap_run_with_progress). */
void modules_render_progress(enum capypkg_bootstrap_event event,
                             const char *name, int index, int total,
                             int rc, void *ctx);

/* FunctionGemma sub-part phase + byte-level observer. */
void modules_model_detail_progress(size_t part, size_t total_parts,
                                   enum capyai_fg_stage_phase phase,
                                   size_t cur_bytes, size_t total_bytes,
                                   void *ctx);

#endif /* CONFIG_FIRST_BOOT_MODULES_PROGRESS_H */
