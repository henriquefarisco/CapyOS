/* First-boot downloads, rendered as a fixed set of framebuffer text rows. */
#include "../internal/modules_progress.h"

#include "arch/x86_64/kernel_main_internal.h"
#include "arch/x86_64/timebase.h"
#include "memory/kmem.h"
#include "net/http.h"
#include "security/tls.h"

#include <string.h>

#define PANEL_COLUMNS 96u
#define PANEL_ROWS 27u
#define ITEM_ROWS 2u
#define FIRST_ITEM_ROW 7u
#define DRAW_INTERVAL_US 100000u
#define RATE_INTERVAL_US 250000u

enum transfer_phase {
    TRANSFER_QUEUED, TRANSFER_CONNECTING, TRANSFER_DOWNLOADING, TRANSFER_RETRYING,
    TRANSFER_VERIFYING, TRANSFER_STAGED, TRANSFER_INSTALLING, TRANSFER_DONE, TRANSFER_FAILED,
};

struct modules_transfer {
    char name[CAPYPKG_NAME_MAX];
    uint64_t received, total, sample_us, sample_bytes;
    uint32_t rate;
    enum transfer_phase phase;
};

struct modules_display {
    char rows[PANEL_ROWS][PANEL_COLUMNS + 1u];
    uint32_t colors[PANEL_ROWS];
    unsigned cols, rows_visible;
    int valid;
};

static unsigned min_unsigned(unsigned a, unsigned b) { return a < b ? a : b; }

static int prepare_items(struct modules_ui_state *st, size_t count) {
    if (count <= st->capacity) return 1;
    /* The catalogue and bootstrap have bounded counts. */
    if (count > 512u) return 0;
    struct modules_transfer *items = kalloc(count * sizeof(*items));
    if (!items) return 0;
    memory_zero(items, count * sizeof(*items));
    if (st->items) {
        memcpy(items, st->items, st->count * sizeof(*items));
        kfree(st->items);
    }
    st->items = items;
    st->capacity = count;
    return 1;
}

void modules_reset_progress(struct modules_ui_state *st, int model) {
    st->total = st->count = st->completed = st->failed = st->page = 0;
    st->sample_us = st->sample_bytes = st->rate = 0;
    st->active = st->workers = 0;
    st->browse = 0;
    st->model = model;
    st->status[0] = '\0';
}

void modules_invalidate_progress(struct modules_ui_state *st) {
    if (st->display) st->display->valid = 0;
}

void modules_close_progress(struct modules_ui_state *st) {
    if (st->items) kfree(st->items);
    if (st->display) kfree(st->display);
}

static void append(char line[PANEL_COLUMNS + 1u], const char *text) {
    config_buffer_append(line, PANEL_COLUMNS + 1u, text);
}

static void number(char line[PANEL_COLUMNS + 1u], uint64_t value) {
    char text[12];
    config_u32_to_string((uint32_t)(value > UINT32_MAX ? UINT32_MAX : value), text, sizeof(text));
    append(line, text);
}

static void bar(char line[PANEL_COLUMNS + 1u], int pct) {
    append(line, "[");
    for (int i = 0; i < 8; ++i) append(line, i < pct * 8 / 100 ? "#" : "-");
    append(line, "] ");
    if (pct < 0) append(line, "--");
    else number(line, (unsigned)pct);
    append(line, "%");
}

static void rate_text(char line[PANEL_COLUMNS + 1u], uint64_t rate) {
    if (rate && rate < 1024u) {
        number(line, rate);
        append(line, " B/s");
    } else {
        number(line, rate / 1024u);
        append(line, " KiB/s");
    }
}

static void draw_row(struct modules_display *view, unsigned row, const char *text, uint32_t fg) {
    if (row >= view->rows_visible) return;
    char next[PANEL_COLUMNS + 1u];
    cstring_copy(next, view->cols + 1u, text);
    char *old = view->rows[row];
    if (strings_equal(old, next) && view->colors[row] == fg) return;
    unsigned old_len = (unsigned)strlen(old), new_len = (unsigned)strlen(next);
    unsigned end = old_len > new_len ? old_len : new_len;
    /* Each differing cell is a dirty rectangle. Overpaint changed glyphs,
     * including spaces left by shorter values, without clearing the row. */
    for (unsigned col = 0; col < end; ++col) {
        char previous = col < old_len ? old[col] : ' ';
        char current = col < new_len ? next[col] : ' ';
        if (current != previous || (current != ' ' && view->colors[row] != fg))
            fbcon_putch_at(col * CELL_W, g_con.origin_y + row * CELL_H, current, fg, g_con.bg);
    }
    cstring_copy(old, sizeof(view->rows[row]), next);
    view->colors[row] = fg;
    /* Serial/debugcon record only rows that changed, independently of GOP. */
    if (text[0]) fbcon_mirror_line(text);
}

static const char *phase_text(const char *lang, enum transfer_phase phase) {
    switch (phase) {
    case TRANSFER_CONNECTING: return L(lang, "Conectando", "Connecting", "Conectando");
    case TRANSFER_DOWNLOADING: return L(lang, "Baixando", "Downloading", "Descargando");
    case TRANSFER_RETRYING: return L(lang, "Retomando", "Retrying", "Reintentando");
    case TRANSFER_VERIFYING: return L(lang, "SHA-256", "SHA-256", "SHA-256");
    case TRANSFER_STAGED: return L(lang, "Verificado", "Verified", "Verificado");
    case TRANSFER_INSTALLING: return L(lang, "Instalando", "Installing", "Instalando");
    case TRANSFER_DONE: return L(lang, "Concluido", "Done", "Completado");
    case TRANSFER_FAILED: return L(lang, "Falhou", "Failed", "Fallo");
    default: return L(lang, "Na fila", "Queued", "En cola");
    }
}

static uint32_t phase_color(enum transfer_phase phase) {
    switch (phase) {
    case TRANSFER_DONE:
    case TRANSFER_STAGED: return 0x008ce9ad;
    case TRANSFER_FAILED: return 0x00ff9393;
    case TRANSFER_RETRYING: return 0x00ffd180;
    case TRANSFER_CONNECTING:
    case TRANSFER_DOWNLOADING:
    case TRANSFER_VERIFYING:
    case TRANSFER_INSTALLING: return 0x009eddff;
    default: return g_con.fg;
    }
}

static int on_worker(enum transfer_phase phase) {
    return phase >= TRANSFER_CONNECTING && phase <= TRANSFER_VERIFYING;
}

static size_t browse_items(struct modules_ui_state *st, unsigned slots, size_t indices[PANEL_ROWS]) {
    if (!slots) return 0;
    char key;
    for (unsigned n = 0; n < 8u && kernel_input_trygetc(&key); ++n) {
        if (key == '[' || key == ']') {
            if (!st->browse) {
                st->page = 0;
                while (st->page < st->count && !on_worker(st->items[st->page].phase)) ++st->page;
                st->page = min_unsigned((unsigned)st->page, st->count > slots ? (unsigned)(st->count - slots) : 0u);
            }
            st->browse = 1;
            if (key == '[') st->page = st->page > slots ? st->page - slots : 0u;
            if (key == ']' && st->page + slots < st->count) st->page += slots;
        } else if (key == 'f' || key == 'F') {
            st->browse = 0;
        }
    }

    size_t count = 0, first = st->count;
    if (!st->browse) {
        for (size_t i = 0; i < st->count && count < slots; ++i) {
            if (!on_worker(st->items[i].phase) && st->items[i].phase != TRANSFER_INSTALLING)
                continue;
            indices[count++] = i;
            if (first == st->count) first = i;
        }
        if (first == st->count) {
            first = 0;
            while (first < st->count && st->items[first].phase >= TRANSFER_DONE) ++first;
        }
    } else {
        first = st->page;
    }
    if (!st->browse && first + slots > st->count)
        first = st->count > slots ? st->count - slots : 0;
    for (size_t i = first; i < st->count && count < slots; ++i) {
        int present = 0;
        for (size_t j = 0; j < count; ++j) present |= indices[j] == i;
        if (!present) indices[count++] = i;
    }
    return count;
}

static void item_rows(const struct modules_ui_state *st, struct modules_display *view,
                       unsigned row, size_t index) {
    const struct modules_transfer *item = &st->items[index];
    char line[PANEL_COLUMNS + 1u] = "";
    if (st->model) {
        append(line, L(st->language, "Chunk ", "Chunk ", "Parte "));
        number(line, index + 1u);
        append(line, "/");
        number(line, st->total);
    } else {
        append(line, item->name);
    }
    draw_row(view, row, line, g_con.fg);

    line[0] = '\0';
    append(line, phase_text(st->language, item->phase));
    append(line, " ");
    const int pct = item->phase == TRANSFER_DONE || item->phase == TRANSFER_STAGED ? 100 :
                    (item->total ? (int)(item->received * 100u / item->total) : -1);
    bar(line, pct);
    append(line, " ");
    number(line, item->received / 1024u);
    append(line, "/");
    if (item->total) number(line, item->total / 1024u);
    else append(line, "--");
    append(line, " KiB");
    if (view->cols >= 54u && item->phase == TRANSFER_DOWNLOADING && item->rate) {
        append(line, "  ");
        rate_text(line, item->rate);
    }
    draw_row(view, row + 1u, line, phase_color(item->phase));
}

static void render_overview(const struct modules_ui_state *st, struct modules_display *view) {
    const char *lang = st->language;
    char line[PANEL_COLUMNS + 1u] = "";
    draw_row(view, 0, "CapyOS", g_con.fg);
    draw_row(view, 1, st->model ? "FunctionGemma" :
             L(lang, "Instalando modulos", "Installing modules", "Instalando modulos"), g_con.fg);

    uint64_t remaining = 0;
    size_t progress = 0;
    size_t queued = 0;
    int unknown = st->count < st->total;
    for (size_t i = 0; i < st->count; ++i) {
        const struct modules_transfer *item = &st->items[i];
        queued += item->phase == TRANSFER_QUEUED;
        if (item->phase == TRANSFER_DONE || item->phase == TRANSFER_FAILED) progress += 100u;
        else if (item->phase >= TRANSFER_STAGED) progress += 95u;
        else if (item->total) progress += (size_t)(item->received * 90u / item->total);
        if (item->phase >= TRANSFER_STAGED) continue;
        unknown |= item->total == 0;
        if (item->total > item->received) remaining += item->total - item->received;
    }
    size_t finished = st->completed + st->failed;
    int overall = st->total ? (int)((st->count ? progress : finished * 100u) / st->total) : 0;
    if (st->total && finished == st->total) overall = 100;

    append(line, L(lang, "Total ", "Overall ", "Total "));
    bar(line, overall);
    append(line, "  (");
    number(line, finished);
    append(line, "/");
    number(line, st->total);
    append(line, st->model ? L(lang, " partes)", " parts)", " partes)") :
                            L(lang, " pacotes)", " packages)", " paquetes)"));
    draw_row(view, 2, line, g_con.fg);

    line[0] = '\0';
    append(line, L(lang, "Vel: ", "Rate: ", "Vel: "));
    rate_text(line, st->rate);
    append(line, "   ETA: ");
    if (unknown || (remaining && !st->rate)) {
        append(line, "--");
    } else {
        uint64_t seconds = remaining ? (remaining + st->rate - 1u) / st->rate : 0u;
        if (seconds >= 60u) {
            number(line, seconds / 60u);
            append(line, "m ");
        }
        number(line, seconds % 60u);
        append(line, "s");
    }
    draw_row(view, 3, line, g_con.fg);

    line[0] = '\0';
    append(line, "Workers: ");
    number(line, st->active);
    append(line, "/");
    number(line, st->workers);
    append(line, L(lang, "   Fila: ", "   Queued: ", "   Cola: "));
    number(line, queued);
    draw_row(view, 4, line, g_con.fg);

    line[0] = '\0';
    append(line, L(lang, "Concluidos: ", "Completed: ", "Completados: "));
    number(line, st->completed);
    append(line, L(lang, "   Falhas: ", "   Failed: ", "   Fallos: "));
    number(line, st->failed);
    draw_row(view, 5, line, g_con.fg);
}

void modules_force_render(struct modules_ui_state *st) {
    st->last_draw_us = x64_timebase_now_us();
    if (!st->display) {
        st->display = kalloc(sizeof(*st->display));
        if (!st->display) return;
        st->display->valid = 0;
    }

    struct modules_display *view = st->display;
    const unsigned cols = min_unsigned(g_con.cols, PANEL_COLUMNS);
    const unsigned rows = min_unsigned(g_con.rows, PANEL_ROWS);
    if (!cols || rows < FIRST_ITEM_ROW + 3u) return;
    if (!view->valid || view->cols != cols || view->rows_visible != rows) {
        vga_clear();
        memory_zero(view, sizeof(*view));
        view->cols = cols;
        view->rows_visible = rows;
        view->valid = 1;
    }

    render_overview(st, view);
    const unsigned slots = (rows - FIRST_ITEM_ROW - 3u) / ITEM_ROWS;
    size_t indices[PANEL_ROWS];
    size_t shown = browse_items(st, slots, indices);
    draw_row(view, 6, st->count > slots ?
             L(st->language, "[ ] Paginas   F Seguir", "[ ] Browse   F Follow", "[ ] Paginas   F Seguir") :
             "", g_con.fg);
    unsigned row = FIRST_ITEM_ROW;
    for (size_t i = 0; i < shown; ++i, row += ITEM_ROWS)
        item_rows(st, view, row, indices[i]);
    for (; row < rows - 3u; ++row) draw_row(view, row, "", g_con.fg);
    draw_row(view, row++, st->status, g_con.fg);
    /* Keep ordinary wizard and audit output below the download panel. */
    g_con.col = 0;
    g_con.row = row;
}

static void maybe_render(struct modules_ui_state *st) {
    if (x64_timebase_now_us() - st->last_draw_us >= DRAW_INTERVAL_US)
        modules_force_render(st);
}

void modules_pool_sample(void *ctx, uint64_t received, unsigned active, unsigned workers) {
    struct modules_ui_state *st = ctx;
    uint64_t now = x64_timebase_now_us();
    int workers_changed = st->active != active || st->workers != workers;
    if (!received && !active) {
        st->sample_bytes = st->rate = 0;
        st->sample_us = now;
    } else if (now - st->sample_us >= RATE_INTERVAL_US) {
        uint64_t instantaneous = (received - st->sample_bytes) * 1000000u / (now - st->sample_us);
        st->rate = st->rate ? (st->rate + instantaneous) / 2u : instantaneous;
        st->sample_bytes = received;
        st->sample_us = now;
    }
    st->active = active;
    st->workers = workers;
    if (!active) st->rate = 0;
    if (workers_changed) modules_force_render(st);
    else maybe_render(st);
}

static void update_item(struct modules_transfer *item, enum transfer_phase phase,
                         uint64_t received, uint64_t total) {
    if (total) item->total = total;
    if (phase == TRANSFER_CONNECTING || phase == TRANSFER_DOWNLOADING || phase == TRANSFER_RETRYING ||
        total || received) {
        item->received = item->total && received > item->total ? item->total : received;
    }
    if ((phase == TRANSFER_DONE || phase == TRANSFER_STAGED) && item->total)
        item->received = item->total;
    if (phase == TRANSFER_DOWNLOADING) {
        uint64_t now = x64_timebase_now_us();
        if (!item->sample_us || item->received < item->sample_bytes) {
            item->sample_us = now;
            item->sample_bytes = item->received;
            item->rate = 0;
        } else if (now - item->sample_us >= RATE_INTERVAL_US) {
            item->rate = (uint32_t)((item->received - item->sample_bytes) * 1000000u /
                                   (now - item->sample_us));
            item->sample_us = now;
            item->sample_bytes = item->received;
        }
    }
    item->phase = phase;
}

void modules_install_observer(const char *name, enum capypkg_install_phase phase,
                              uint64_t cur, uint64_t total, void *ctx) {
    static const enum transfer_phase phases[] = {
        [CAPYPKG_INSTALL_PHASE_RESOLVE] = TRANSFER_INSTALLING,
        [CAPYPKG_INSTALL_PHASE_DOWNLOAD] = TRANSFER_DOWNLOADING,
        [CAPYPKG_INSTALL_PHASE_VERIFY] = TRANSFER_VERIFYING,
        [CAPYPKG_INSTALL_PHASE_STAGE] = TRANSFER_INSTALLING,
        [CAPYPKG_INSTALL_PHASE_DONE] = TRANSFER_DONE,
        [CAPYPKG_INSTALL_PHASE_RETRY] = TRANSFER_RETRYING,
        [CAPYPKG_INSTALL_PHASE_CONNECT] = TRANSFER_CONNECTING,
        [CAPYPKG_INSTALL_PHASE_FETCHED] = TRANSFER_STAGED,
        [CAPYPKG_INSTALL_PHASE_FAILED] = TRANSFER_FAILED,
    };
    struct modules_ui_state *st = ctx;
    for (size_t i = 0; i < st->count; ++i) {
        if (!name || !strings_equal(st->items[i].name, name)) continue;
        update_item(&st->items[i], phases[phase], cur, total);
        break;
    }
    maybe_render(st);
}

void modules_model_progress(size_t verified, size_t total, void *ctx) {
    struct modules_ui_state *st = ctx;
    st->completed = verified;
    st->total = total;
    if (verified == total) modules_force_render(st);
    else maybe_render(st);
}

void modules_model_detail_progress(size_t part, size_t total_parts,
                                   enum capyai_fg_stage_phase phase,
                                   size_t cur, size_t total, void *ctx) {
    static const enum transfer_phase phases[] = {
        [CAPYAI_FG_PHASE_CHECK] = TRANSFER_VERIFYING,
        [CAPYAI_FG_PHASE_DOWNLOAD] = TRANSFER_DOWNLOADING,
        [CAPYAI_FG_PHASE_VERIFY] = TRANSFER_VERIFYING,
        [CAPYAI_FG_PHASE_WRITE] = TRANSFER_INSTALLING,
        [CAPYAI_FG_PHASE_RETRY] = TRANSFER_RETRYING,
        [CAPYAI_FG_PHASE_QUEUED] = TRANSFER_QUEUED,
        [CAPYAI_FG_PHASE_CONNECT] = TRANSFER_CONNECTING,
        [CAPYAI_FG_PHASE_DONE] = TRANSFER_DONE,
        [CAPYAI_FG_PHASE_FAILED] = TRANSFER_FAILED,
    };
    struct modules_ui_state *st = ctx;
    st->total = total_parts;
    if (phase == CAPYAI_FG_PHASE_SEAL) {
        cstring_copy(st->status, sizeof(st->status), L(st->language, "Selando modelo...", "Sealing model...", "Sellando modelo..."));
    } else if (part < total_parts && prepare_items(st, total_parts)) {
        if (!st->count) {
            memory_zero(st->items, total_parts * sizeof(*st->items));
            st->count = total_parts;
        }
        struct modules_transfer *item = &st->items[part];
        if (phases[phase] == TRANSFER_FAILED && item->phase != TRANSFER_FAILED) ++st->failed;
        update_item(item, phases[phase], cur, total);
    }
    maybe_render(st);
}

static void status_error(struct modules_ui_state *st, const char *prefix, const char *detail) {
    cstring_copy(st->status, sizeof(st->status), prefix);
    config_buffer_append(st->status, sizeof(st->status), "  ");
    config_buffer_append(st->status, sizeof(st->status), detail);
}

void modules_render_progress(enum capypkg_bootstrap_event event, const char *name,
                             int index, int total, int rc, void *ctx) {
    struct modules_ui_state *st = ctx;
    struct modules_transfer *item = index > 0 && (size_t)index <= st->count ?
                                    &st->items[index - 1] : NULL;
    const char *lang = st->language;
    if (total > 0) st->total = (size_t)total;
    switch (event) {
    case CAPYPKG_BOOTSTRAP_EVENT_REPO_REGISTER:
        cstring_copy(st->status, sizeof(st->status), L(lang, "Registrando repositorio...", "Registering repository...", "Registrando repositorio..."));
        break;
    case CAPYPKG_BOOTSTRAP_EVENT_REPO_REGISTER_FAIL:
        status_error(st, L(lang, "Falha no repositorio", "Repository failed", "Fallo en repositorio"),
                     capypkg_result_label(rc));
        break;
    case CAPYPKG_BOOTSTRAP_EVENT_INDEX_FETCH:
        cstring_copy(st->status, sizeof(st->status), L(lang, "Baixando indice...", "Downloading module index...", "Descargando indice..."));
        break;
    case CAPYPKG_BOOTSTRAP_EVENT_INDEX_FETCH_FAIL:
        status_error(st, L(lang, "Falha no indice", "Index download failed", "Fallo en indice"),
                     http_error_string(http_last_error()));
        break;
    case CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_QUEUED:
        if (index > 0 && (size_t)index == st->count + 1u && prepare_items(st, st->total)) {
            struct capypkg_entry entry;
            item = &st->items[st->count++];
            memory_zero(item, sizeof(*item));
            cstring_copy(item->name, sizeof(item->name), name);
            if (capypkg_available_get(name, &entry) == CAPYPKG_OK) item->total = entry.size_bytes;
        }
        if (index != total) return;
        st->status[0] = '\0';
        break;
    case CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_BEGIN:
        if (item && item->phase != TRANSFER_FAILED) item->phase = TRANSFER_INSTALLING;
        st->status[0] = '\0';
        break;
    case CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_OK:
        ++st->completed;
        if (item) update_item(item, TRANSFER_DONE, item->total, item->total);
        break;
    case CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_FAIL:
        ++st->failed;
        if (item) item->phase = TRANSFER_FAILED;
        status_error(st, name, capypkg_result_label(rc));
        break;
    case CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_RETRY:
        if (item) item->phase = TRANSFER_RETRYING;
        break;
    case CAPYPKG_BOOTSTRAP_EVENT_SWEEP_DONE:
        break;
    default:
        return;
    }
    modules_force_render(st);
}
