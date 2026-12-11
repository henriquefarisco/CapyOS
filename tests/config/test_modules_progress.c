#include "arch/x86_64/kernel_main_internal.h"
#include "config/internal/modules_progress.h"
#include "memory/kmem.h"
#include "net/http.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COLS 64u
#define ROWS 18u
#define ITEM_BYTES (64u * 1024u)

fbcon_t g_con = {.cols = COLS, .rows = ROWS, .origin_y = 32, .fg = 0xffffff};
static char screen[ROWS][COLS + 1u];
static unsigned clears, draws;
static unsigned row_draws[ROWS];
static uint64_t now = 1000000u;
static char next_key;

void vga_clear(void) {
    ++clears;
    for (unsigned row = 0; row < ROWS; ++row) memset(screen[row], ' ', COLS);
}

void fbcon_putch_at(uint32_t x, uint32_t y, char glyph, uint32_t fg, uint32_t bg) {
    (void)fg;
    assert(bg == g_con.bg);
    assert(x % CELL_W == 0 && x / CELL_W < COLS);
    assert(y >= g_con.origin_y);
    y -= g_con.origin_y;
    assert(y % CELL_H == 0 && y / CELL_H < ROWS);
    ++draws;
    ++row_draws[y / CELL_H];
    screen[y / CELL_H][x / CELL_W] = glyph;
}

void fbcon_mirror_line(const char *line) { assert(line[0]); }
uint64_t x64_timebase_now_us(void) { return now; }
void *kalloc(size_t size) { return malloc(size); }
void kfree(void *ptr) { free(ptr); }

int kernel_input_trygetc(char *out) {
    if (!next_key) return 0;
    *out = next_key;
    next_key = '\0';
    return 1;
}

int capypkg_available_get(const char *name, struct capypkg_entry *out) {
    assert(name[0]);
    out->size_bytes = ITEM_BYTES;
    return CAPYPKG_OK;
}

const char *capypkg_result_label(int rc) { return rc ? "Error" : "OK"; }
int http_last_error(void) { return 0; }
const char *http_error_string(int error) { return error ? "HTTP error" : "OK"; }

void config_buffer_append(char *dst, size_t capacity, const char *src) {
    size_t used = strlen(dst);
    assert(used < capacity);
    snprintf(dst + used, capacity - used, "%s", src);
}

void config_u32_to_string(uint32_t value, char *dst, size_t capacity) {
    snprintf(dst, capacity, "%u", value);
}

static void expect_row(unsigned row, const char *text) {
    size_t length = strlen(text);
    if (strncmp(screen[row], text, length) != 0)
        fprintf(stderr, "row %u expected [%s], got [%s]\n", row, text, screen[row]);
    assert(strncmp(screen[row], text, length) == 0);
    for (size_t col = length; col < COLS; ++col) assert(screen[row][col] == ' ');
}

int main(void) {
    struct modules_ui_state state = {.language = "en"};
    static const char *const packages[] = {"alpha", "beta", "gamma", "delta"};
    modules_reset_progress(&state, 0);
    for (int i = 0; i < 4; ++i)
        modules_render_progress(CAPYPKG_BOOTSTRAP_EVENT_PACKAGE_QUEUED, packages[i], i + 1, 4, 0, &state);
    modules_pool_sample(&state, 0, 0, 4);
    for (int i = 0; i < 4; ++i)
        modules_install_observer(packages[i], CAPYPKG_INSTALL_PHASE_DOWNLOAD, 0, ITEM_BYTES, &state);
    modules_pool_sample(&state, 0, 4, 4);
    expect_row(4, "Workers: 4/4   Queued: 0");
    expect_row(7, "alpha");
    expect_row(8, "Downloading [--------] 0% 0/64 KiB");
    assert(clears == 1);

    draws = 0;
    memset(row_draws, 0, sizeof(row_draws));
    now += 500000u;
    modules_install_observer("alpha", CAPYPKG_INSTALL_PHASE_DOWNLOAD, ITEM_BYTES / 2u, ITEM_BYTES, &state);
    modules_pool_sample(&state, ITEM_BYTES / 2u, 4, 4);
    modules_force_render(&state);
    expect_row(3, "Rate: 64 KiB/s   ETA: 4s");
    expect_row(8, "Downloading [####----] 50% 32/64 KiB  64 KiB/s");
    assert(draws > 0 && draws < COLS);
    assert(!row_draws[0] && !row_draws[4] && !row_draws[7] && !row_draws[10]);
    draws = 0;
    modules_force_render(&state);
    assert(draws == 0 && clears == 1);

    modules_pool_sample(&state, ITEM_BYTES / 2u, 0, 4);
    expect_row(3, "Rate: 0 KiB/s   ETA: --");
    expect_row(4, "Workers: 0/4   Queued: 0");
    assert(clears == 1);

    modules_reset_progress(&state, 1);
    for (size_t part = 0; part < 149; ++part)
        modules_model_detail_progress(part, 149, CAPYAI_FG_PHASE_QUEUED, 0, ITEM_BYTES, &state);
    modules_model_detail_progress(0, 149, CAPYAI_FG_PHASE_RETRY, ITEM_BYTES / 2u, ITEM_BYTES, &state);
    modules_force_render(&state);
    expect_row(1, "FunctionGemma");
    expect_row(7, "Chunk 1/149");
    expect_row(8, "Retrying [####----] 50% 32/64 KiB");

    next_key = ']';
    modules_force_render(&state);
    expect_row(7, "Chunk 5/149");
    expect_row(8, "Queued [--------] 0% 0/64 KiB");
    next_key = 'F';
    modules_force_render(&state);
    expect_row(7, "Chunk 1/149");
    assert(clears == 1);

    modules_invalidate_progress(&state);
    modules_force_render(&state);
    assert(clears == 2);
    expect_row(7, "Chunk 1/149");
    modules_close_progress(&state);
    puts("[ok] package and chunk panel redraws only changed cells and handles paging");
    return 0;
}
