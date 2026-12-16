/* End-to-end host regression test for CapyAI full-profile delivery gating,
 * on-demand chat runtime initialization, persistent per-user permissions, and
 * full .txt create/edit/delete lifecycle on a real CapyFS v3 volume.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apps/capyai_chat.h"
#include "arch/x86_64/storage_runtime.h"
#include "auth/session.h"
#include "auth/user_prefs.h"
#include "boot/boot_slot.h"
#include "drivers/timer/pit.h"
#include "fs/block.h"
#include "fs/buffer.h"
#include "fs/capyfs_v3.h"
#include "fs/vfs.h"
#include "gui/compositor.h"
#include "gui/compositor_v2.h"
#include "gui/desktop_runtime.h"
#include "gui/font.h"
#include "kernel/log/klog.h"
#include "kernel/task.h"
#include "kernel/worker.h"
#include "lang/localization.h"
#include "memory/kmem.h"
#include "net/http.h"
#include "net/stack.h"
#include "services/capyai.h"
#include "services/capyai_async.h"
#include "services/capyai_model_store.h"
#include "services/capyai_system_actions.h"
#include "services/install_profile.h"
#include "shell/core.h"

#define DISK_BLOCKS 2048u

static uint8_t g_disk_bytes[DISK_BLOCKS * CAPYFS_V3_BLOCK_SIZE];
static struct block_device g_bdev;
static struct super_block g_sb;
static struct task g_main_task;
static uint64_t g_now_ticks = 1000u;

static int g_delivery_pool_creates = 0;
static int g_delivery_submits = 0;
static int g_store_ready = 0;

static int g_async_init_calls = 0;
static int g_async_has_response = 0;
static struct capyai_async_response g_async_response;
static uint64_t g_next_job_id = 1u;

static struct session_context g_desktop_session;
static struct shell_context g_desktop_shell;

static struct gui_window g_win;
static uint32_t g_win_pixels[640 * 500];
static struct gui_theme_palette g_theme = {.ui_scale = 1};
static struct font g_font = {.glyph_width = 8, .glyph_height = 16};

static char *g_model_blob = NULL;
static size_t g_model_blob_len = 0u;

/* ---- Freestanding / kernel host adapters ---- */

void *kalloc(size_t size) { return calloc(1u, size ? size : 1u); }
void kfree(void *ptr) { free(ptr); }
uint64_t pit_ticks(void) { return g_now_ticks; }
struct task *task_current(void) { return &g_main_task; }
void klog(int level, const char *msg) { (void)level; (void)msg; }
void klog_dec(int level, const char *msg, uint32_t v) {
    (void)level; (void)msg; (void)v;
}
void klog_hex(int level, const char *msg, uint64_t n) {
    (void)level; (void)msg; (void)n;
}

const char *localization_normalize_language(const char *lang) {
    if (!lang) return NULL;
    if (strcmp(lang, "pt-BR") == 0 || strcmp(lang, "en") == 0 ||
        strcmp(lang, "es") == 0) {
        return lang;
    }
    return NULL;
}

/* ---- Block device + CapyFS v3 helpers ---- */

static int ram_read_block(void *ctx, uint32_t block_no, void *buffer) {
    (void)ctx;
    if (block_no >= DISK_BLOCKS) return -1;
    memcpy(buffer, g_disk_bytes + (size_t)block_no * CAPYFS_V3_BLOCK_SIZE,
           CAPYFS_V3_BLOCK_SIZE);
    return 0;
}

static int ram_write_block(void *ctx, uint32_t block_no, const void *buffer) {
    (void)ctx;
    if (block_no >= DISK_BLOCKS) return -1;
    memcpy(g_disk_bytes + (size_t)block_no * CAPYFS_V3_BLOCK_SIZE, buffer,
           CAPYFS_V3_BLOCK_SIZE);
    return 0;
}

static const struct block_device_ops g_ram_ops = {
    .read_block = ram_read_block,
    .write_block = ram_write_block,
};

static void mount_fresh_v3(void) {
    memset(g_disk_bytes, 0, sizeof(g_disk_bytes));
    memset(&g_bdev, 0, sizeof(g_bdev));
    g_bdev.name = "ram-v3";
    g_bdev.block_size = CAPYFS_V3_BLOCK_SIZE;
    g_bdev.block_count = DISK_BLOCKS;
    g_bdev.ops = &g_ram_ops;
    buffer_cache_init();
    vfs_init();
    assert(capyfs_v3_format(&g_bdev, DISK_BLOCKS, NULL) == 0);
    memset(&g_sb, 0, sizeof(g_sb));
    assert(mount_capyfs_v3(&g_bdev, &g_sb) == 0);
    assert(vfs_mount_root(&g_sb) == 0);
}

static void cold_remount_v3(void) {
    assert(buffer_cache_sync(&g_bdev) == 0);
    buffer_cache_invalidate(&g_bdev);
    vfs_init();
    memset(&g_sb, 0, sizeof(g_sb));
    assert(mount_capyfs_v3(&g_bdev, &g_sb) == 0);
    assert(vfs_mount_root(&g_sb) == 0);
}

static void root_write_file(const char *path, const char *text) {
    struct session_context *prev = session_active();
    struct dentry *d = NULL;
    struct file *f;
    size_t len = strlen(text);
    session_set_active(NULL);
    if (vfs_lookup(path, &d) != 0) {
        assert(vfs_create(path, VFS_MODE_FILE, NULL) == 0);
    } else if (d && d->refcount) {
        d->refcount--;
    }
    (void)vfs_truncate(path, 0u);
    f = vfs_open(path, VFS_OPEN_WRITE);
    assert(f != NULL);
    if (len > 0u) assert(vfs_write(f, text, len) == (long)len);
    assert(vfs_close(f) == 0);
    session_set_active(prev);
}

/* ---- Delivery stubs ---- */

size_t capyai_fg_store_buffer_bytes(void) { return 4096u; }
int capyai_fg_store_ready(void) { return g_store_ready; }
int capyai_fg_store_stage_observed(capyai_fg_fetch_fn fetch, void *ctx, void *buffer,
                          size_t buffer_bytes, capyai_fg_progress_fn progress,
                          capyai_fg_detail_progress_fn detail, void *progress_ctx) {
    (void)progress; (void)detail; (void)progress_ctx;
    (void)fetch; (void)ctx; (void)buffer; (void)buffer_bytes;
    return CAPYAI_FG_STAGE_OK;
}
int capyai_fg_store_stage_progress(capyai_fg_fetch_fn fetch, void *ctx, void *buffer,
                          size_t buffer_bytes, capyai_fg_progress_fn progress, void *progress_ctx) {
    return capyai_fg_store_stage_observed(fetch, ctx, buffer, buffer_bytes,
                                          progress, NULL, progress_ctx);
}
int http_download_https_progress(const char *url, uint8_t *out, size_t cap,
                                 size_t *bytes, http_progress_fn cb, void *ctx) {
    (void)url; (void)out; (void)cap; (void)bytes; (void)cb; (void)ctx;
    return -1;
}
int http_download_https(const char *url, uint8_t *out, size_t cap,
                        size_t *bytes) {
    return http_download_https_progress(url, out, cap, bytes, NULL, NULL);
}
int x64_storage_runtime_current_boot_attempt(
    struct boot_slot_attempt_handoff *out) {
    memset(out, 0, sizeof(*out));
    out->flags = BOOT_HANDOFF_SLOT_ATTEMPT_VALID;
    out->slot = 0u;
    out->generation = 1u;
    return 0;
}
int boot_slot_snapshot_get(struct boot_slot_snapshot *out) {
    memset(out, 0, sizeof(*out));
    out->generation = 1u;
    out->manager.active_slot = 0u;
    out->manager.confirmed_slot = 0u;
    out->manager.slots[0].health_confirmed = 1u;
    return 0;
}
int net_stack_status(struct net_stack_status *out) {
    memset(out, 0, sizeof(*out));
    out->ready = 1;
    out->ipv4.addr = 0x0A00020Fu;
    return 0;
}
int worker_pool_create(const char *name, uint32_t threads) {
    (void)name; (void)threads;
    g_delivery_pool_creates++;
    return 1;
}
int worker_pool_submit(uint32_t pool_id, worker_fn fn, void *ctx) {
    (void)pool_id; (void)fn; (void)ctx;
    g_delivery_submits++;
    return 0;
}
void compositor_latency_reset(void) {}
void compositor_stats_get(struct compositor_stats *out) {
    if (out) memset(out, 0, sizeof(*out));
}

/* ---- GUI + Shell + Async stubs driving real capyai_chat.c + executor ---- */

uint8_t compositor_ui_scale(void) { return 1u; }
const struct gui_theme_palette *compositor_theme(void) { return &g_theme; }
const struct font *font_default(void) { return &g_font; }
void font_draw_string(struct gui_surface *s, const struct font *f, int32_t x,
                      int32_t y, const char *text, uint32_t color) {
    (void)s; (void)f; (void)x; (void)y; (void)text; (void)color;
}
struct gui_window *compositor_create_window(const char *title, int32_t x,
                                            int32_t y, uint32_t w, uint32_t h) {
    memset(&g_win, 0, sizeof(g_win));
    g_win.id = 1u;
    strncpy(g_win.title, title ? title : "", sizeof(g_win.title) - 1u);
    g_win.frame.x = x;
    g_win.frame.y = y;
    g_win.frame.width = w;
    g_win.frame.height = h;
    g_win.surface.pixels = g_win_pixels;
    g_win.surface.width = w;
    g_win.surface.height = h;
    g_win.surface.pitch = w * 4u;
    g_win.visible = 1;
    return &g_win;
}
void compositor_show_window(uint32_t id) { (void)id; g_win.visible = 1; }
void compositor_focus_window(uint32_t id) { (void)id; g_win.focused = 1; }
void compositor_invalidate(uint32_t id) { (void)id; }

static struct gui_theme_v2 g_theme_v2 = {.shell_mode = CAPY_SHELL_CLASSIC};
const struct gui_theme_v2 *comp2_theme(void) { return &g_theme_v2; }
void comp2_fill_rect_alpha(struct gui_surface *d, const struct gui_rect *c,
                           const struct gui_rect *r, uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)r; (void)col; (void)a;
}
void comp2_fill_rounded_rect(struct gui_surface *d, const struct gui_rect *c,
                             const struct gui_rect *r, uint32_t rad,
                             uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)r; (void)rad; (void)col; (void)a;
}
void comp2_stroke_rounded_rect(struct gui_surface *d, const struct gui_rect *c,
                               const struct gui_rect *r, uint32_t rad,
                               uint32_t bw, uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)r; (void)rad; (void)bw; (void)col; (void)a;
}
void comp2_fill_rounded_rect_vgrad(struct gui_surface *d,
                                   const struct gui_rect *c,
                                   const struct gui_rect *r, uint32_t rad,
                                   uint32_t top, uint32_t bot, uint8_t a) {
    (void)d; (void)c; (void)r; (void)rad; (void)top; (void)bot; (void)a;
}
void comp2_draw_circle_aa(struct gui_surface *d, const struct gui_rect *c,
                          int32_t cx, int32_t cy, int32_t rad,
                          uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)cx; (void)cy; (void)rad; (void)col; (void)a;
}
void comp2_draw_line_aa(struct gui_surface *d, const struct gui_rect *c,
                        int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                        uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)x0; (void)y0; (void)x1; (void)y1;
    (void)col; (void)a;
}
void comp2_draw_glass_rim(struct gui_surface *d, const struct gui_rect *c,
                          const struct gui_rect *r, uint32_t rad,
                          uint32_t col, uint8_t oa, uint8_t sa) {
    (void)d; (void)c; (void)r; (void)rad; (void)col; (void)oa; (void)sa;
}
void comp2_draw_icon(struct gui_surface *d, const struct gui_rect *c,
                     int32_t x, int32_t y, uint32_t sz, uint16_t id,
                     uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)x; (void)y; (void)sz; (void)id; (void)col; (void)a;
}
uint32_t comp2_measure_text(uint8_t role, const char *utf8) {
    (void)role; return utf8 ? (uint32_t)strlen(utf8) * 8u : 0u;
}
uint32_t comp2_text_line_height(uint8_t role) { (void)role; return 16u; }
void comp2_draw_text(struct gui_surface *d, const struct gui_rect *c,
                     int32_t x, int32_t y, uint8_t role, const char *s,
                     uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)x; (void)y; (void)role; (void)s; (void)col; (void)a;
}
void comp2_draw_text_ellipsized(struct gui_surface *d, const struct gui_rect *c,
                                int32_t x, int32_t y, uint32_t mw, uint8_t role,
                                const char *s, uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)x; (void)y; (void)mw; (void)role; (void)s;
    (void)col; (void)a;
}

struct session_context *kernel_desktop_shell_session(void) {
    return &g_desktop_session;
}

static int path_in_home_local(const char *path, const char *home) {
    size_t i = 0u;
    if (!path || !home || home[0] != '/' || home[1] == '\0') return 0;
    while (home[i] && path[i] == home[i]) ++i;
    if (home[i] != '\0') return 0;
    return path[i] == '\0' || path[i] == '/';
}

int kernel_desktop_shell_snapshot(struct shell_context *out_ctx,
                                  struct session_context *out_session) {
    *out_session = g_desktop_session;
    if (out_session->user.home[0] == '/' && out_session->user.home[1] != '\0' &&
        !path_in_home_local(out_session->cwd, out_session->user.home)) {
        strncpy(out_session->cwd, out_session->user.home,
                sizeof(out_session->cwd) - 1u);
        out_session->cwd[sizeof(out_session->cwd) - 1u] = '\0';
    }
    memset(out_ctx, 0, sizeof(*out_ctx));
    out_ctx->session = out_session;
    out_ctx->running = 1;
    return 0;
}

int kernel_desktop_dispatch_shell_command_scoped(
    struct shell_context *ctx, char *line, int *out_rc, int wait_if_busy,
    shell_output_write_fn write_cb, shell_output_putc_fn putc_cb,
    shell_output_clear_fn clear_cb) {
    (void)ctx; (void)line; (void)wait_if_busy;
    (void)write_cb; (void)putc_cb; (void)clear_cb;
    if (out_rc) *out_rc = 0;
    return DESKTOP_SHELL_DISPATCH_HANDLED;
}

int kernel_desktop_run_session_operation_scoped(
    struct shell_context *ctx, desktop_session_operation_fn operation,
    void *operation_ctx, int wait_if_busy, int *out_rc) {
    struct session_context *prev = session_active();
    int rc;
    (void)wait_if_busy;
    session_set_active(ctx->session);
    rc = operation(operation_ctx);
    session_set_active(prev);
    if (out_rc) *out_rc = rc;
    return DESKTOP_SHELL_DISPATCH_HANDLED;
}

static char g_last_sys_app[32];
static char g_last_sys_target[192];
static int g_sys_dispatch_calls = 0;

int capyai_native_system_dispatch(void *opaque,
                                  const struct capy_ai_output *tool_call,
                                  char *detail, size_t detail_size) {
    (void)opaque;
    g_sys_dispatch_calls++;
    if (tool_call) {
        strncpy(g_last_sys_app, tool_call->path, sizeof(g_last_sys_app) - 1u);
        g_last_sys_app[sizeof(g_last_sys_app) - 1u] = '\0';
        strncpy(g_last_sys_target, tool_call->content,
                sizeof(g_last_sys_target) - 1u);
        g_last_sys_target[sizeof(g_last_sys_target) - 1u] = '\0';
        if (detail && detail_size > 0u) {
            snprintf(detail, detail_size, "app=%s target=%s", tool_call->path,
                     tool_call->content);
        }
    }
    return 0;
}
int capyai_native_ops_dispatch(void *opaque,
                               const struct capy_ai_output *tool_call,
                               char *detail, size_t detail_size) {
    (void)opaque; (void)tool_call; (void)detail; (void)detail_size;
    return 0;
}

/* Minimal shell helpers consumed by capyai_native_files.c */
size_t shell_cstring_length(const char *s) { return s ? strlen(s) : 0u; }
void shell_trim_trailing_slash(char *path) {
    size_t n = path ? strlen(path) : 0u;
    while (n > 1u && path[n - 1u] == '/') path[--n] = '\0';
}
int shell_resolve_path(struct shell_context *ctx, const char *input, char *out,
                       size_t out_len) {
    if (!ctx || !ctx->session || !input || !input[0]) return -1;
    if (strlen(input) >= CAPY_AI_STR_MAX) return -1;
    return session_resolve_path(ctx->session, input, out, out_len);
}
int shell_path_is_dir(const char *path) {
    struct vfs_stat st;
    return vfs_stat_path(path, &st) == 0 && (st.mode & VFS_MODE_DIR) != 0u;
}
int shell_path_is_file(const char *path) {
    struct vfs_stat st;
    return vfs_stat_path(path, &st) == 0 && (st.mode & VFS_MODE_FILE) != 0u;
}
int shell_join_path(const char *dir, const char *name, char *out,
                    size_t out_len) {
    int n = snprintf(out, out_len, "%s/%s", dir, name);
    return (n > 0 && (size_t)n < out_len) ? 0 : -1;
}
const char *shell_basename(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}
void shell_fill_metadata(struct shell_context *ctx, uint16_t mode,
                         struct vfs_metadata *meta) {
    meta->uid = ctx && ctx->session ? ctx->session->user.uid : 0u;
    meta->gid = ctx && ctx->session ? ctx->session->user.gid : 0u;
    meta->perm = (mode & VFS_MODE_DIR) ? 0755u : 0644u;
}
struct file *shell_open_file_read(const char *path) {
    return vfs_open(path, VFS_OPEN_READ);
}
struct file *shell_open_file_write(const char *path) {
    return vfs_open(path, VFS_OPEN_WRITE);
}

const char *capyai_builtin_model(size_t *out_len) {
    if (out_len) *out_len = g_model_blob_len;
    return g_model_blob;
}

static int legacy_bridge(void *ctx, const char *command_line) {
    struct capyai_async_request_v2 *req = (struct capyai_async_request_v2 *)ctx;
    char detail[CAPYAI_SUMMARY_MAX];
    memset(detail, 0, sizeof(detail));
    return req->base.dispatch(req->base.dispatch_ctx, command_line, detail,
                              sizeof(detail));
}

int capyai_async_init(void) {
    g_async_init_calls++;
    return CAPYAI_ASYNC_OK;
}
int capyai_async_busy(void) { return g_async_has_response; }
int capyai_async_detach(uint64_t job_id) {
    (void)job_id;
    g_async_has_response = 0;
    return CAPYAI_ASYNC_OK;
}
int capyai_async_submit_v2(const struct capyai_async_request_v2 *request,
                           uint64_t *out_job_id) {
    struct capyai_async_request_v2 local_req = *request;
    size_t mlen = 0u;
    const char *model = capyai_builtin_model(&mlen);
    memset(&g_async_response, 0, sizeof(g_async_response));
    g_async_response.job_id = g_next_job_id++;
    g_async_response.client_generation = request->base.client_generation;
    g_async_response.session = request->base.session;
    assert(capyai_execute_intent_v2(
               model, mlen, request->base.intent, "capy", "capysh",
               &request->base.perms, &g_async_response.session, legacy_bridge,
               &local_req, request->typed_dispatch, request->typed_dispatch_ctx,
               &g_async_response.plan, &g_async_response.result) == 0);
    capyai_summary(&g_async_response.plan, &g_async_response.result,
                   g_async_response.summary, sizeof(g_async_response.summary));
    g_async_response.status = CAPYAI_ASYNC_DONE;
    g_async_has_response = 1;
    *out_job_id = g_async_response.job_id;
    return CAPYAI_ASYNC_OK;
}
int capyai_async_submit_v3(const struct capyai_async_request_v3 *request,
                           uint64_t *out_job_id) {
    size_t mlen = 0u;
    const char *model = capyai_builtin_model(&mlen);
    if (!request || request->abi_version != CAPYAI_ASYNC_REQUEST_ABI_V3)
        return CAPYAI_ASYNC_ERR_INVALID;
    memset(&g_async_response, 0, sizeof(g_async_response));
    g_async_response.job_id = g_next_job_id++;
    g_async_response.client_generation = request->v2.base.client_generation;
    g_async_response.mode = request->mode;
    g_async_response.session = request->v2.base.session;
    if (request->mode == CAPYAI_ASYNC_MODE_EXECUTE_PLAN) {
        struct capyai_async_request_v3 local_req = *request;
        g_async_response.proposal = local_req.proposal;
        int rc = capyai_execute_sequence_v1(
            &g_async_response.proposal, &local_req.grant, local_req.now_ms,
            &g_async_response.session, local_req.v2.typed_dispatch,
            local_req.v2.typed_dispatch_ctx, &g_async_response.policy,
            &g_async_response.result, g_async_response.summary,
            sizeof(g_async_response.summary));
        g_async_response.status =
            rc == 0 ? CAPYAI_ASYNC_DONE : CAPYAI_ASYNC_FAILED;
        g_async_has_response = 1;
        *out_job_id = g_async_response.job_id;
        return CAPYAI_ASYNC_OK;
    }
    if (request->mode == CAPYAI_ASYNC_MODE_INTENT &&
        capyai_plan_sequence_v1(model, mlen, request->v2.base.intent, "capy",
                                "capysh", &g_async_response.session,
                                request->user_id, request->now_ms,
                                &g_async_response.proposal,
                                &g_async_response.plan) == 1) {
        g_async_response.has_plan_proposal = 1u;
        snprintf(g_async_response.summary, sizeof(g_async_response.summary),
                 "%s", g_async_response.proposal.summary);
        g_async_response.status = CAPYAI_ASYNC_DONE;
        g_async_has_response = 1;
        *out_job_id = g_async_response.job_id;
        return CAPYAI_ASYNC_OK;
    }
    return capyai_async_submit_v2(&request->v2, out_job_id);
}
int capyai_async_poll(uint64_t job_id, struct capyai_async_response *out) {
    if (!g_async_has_response || g_async_response.job_id != job_id) return 0;
    *out = g_async_response;
    g_async_has_response = 0;
    return 1;
}

static void send_chat_line(const char *line) {
    for (size_t i = 0u; line[i]; ++i) {
        g_win.on_key(&g_win, (uint32_t)(unsigned char)line[i], 0u);
    }
    g_win.on_key(&g_win, (uint32_t)'\n', 0u);
    capyai_chat_pump();
}

static void click_perm_button(int idx) {
    int32_t avail = (int32_t)g_win.frame.width - 8 * 4;
    int32_t bwid = avail / 3;
    int32_t bx = 8 + idx * (bwid + 8);
    g_win.on_mouse(&g_win, bx + 4, 54, 1u);
}

static void load_trained_model(const char *path) {
    FILE *fp = fopen(path, "rb");
    long sz;
    assert(fp != NULL);
    assert(fseek(fp, 0, SEEK_END) == 0);
    sz = ftell(fp);
    assert(sz > 0);
    assert(fseek(fp, 0, SEEK_SET) == 0);
    g_model_blob = (char *)malloc((size_t)sz + 1u);
    assert(g_model_blob != NULL);
    assert(fread(g_model_blob, 1u, (size_t)sz, fp) == (size_t)sz);
    g_model_blob[sz] = '\0';
    g_model_blob_len = (size_t)sz;
    fclose(fp);
}

static void test_delivery_profile_gate(void) {
    const char *basic_ini = "profile=basic\n";
    const char *custom_no_ai =
        "profile=custom\n"
        "bootstrap_repo_name=modules\n"
        "bootstrap_repo_url=https://github.com/henriquefarisco/CapyOS\n"
        "bootstrap_install=org.capyos.ui.widget-core,org.capyos.browser.core\n";
    const char *custom_with_ai =
        "profile=custom\n"
        "bootstrap_repo_name=modules\n"
        "bootstrap_repo_url=https://github.com/henriquefarisco/CapyOS\n"
        "bootstrap_install=org.capyos.ui.widget-core,org.capyos.ai.assistant\n";
    const char *full_ini =
        "profile=full\n"
        "bootstrap_repo_name=modules\n"
        "bootstrap_repo_url=https://github.com/henriquefarisco/CapyOS\n";

    assert(!capyai_fg_delivery_profile_allows(NULL, 0u));
    assert(!capyai_fg_delivery_profile_allows("", 0u));
    assert(!capyai_fg_delivery_profile_allows(basic_ini, strlen(basic_ini)));
    assert(!capyai_fg_delivery_profile_allows("profile=invalid\n", 16u));
    assert(!capyai_fg_delivery_profile_allows(custom_no_ai,
                                              strlen(custom_no_ai)));
    assert(capyai_fg_delivery_profile_allows(custom_with_ai,
                                             strlen(custom_with_ai)));
    assert(capyai_fg_delivery_profile_allows(full_ini, strlen(full_ini)));

    session_set_active(NULL);
    assert(vfs_create("/system", VFS_MODE_DIR, NULL) == 0);
    assert(vfs_create("/system/install", VFS_MODE_DIR, NULL) == 0);
    root_write_file("/system/first-run.done", "completed\n");

    /* 1. Missing profile.ini => basic => NO background & NO pre-login AI stage */
    g_store_ready = 0;
    capyai_fg_delivery_poll();
    assert(g_delivery_pool_creates == 0 && g_delivery_submits == 0);
    assert(capyai_fg_delivery_needs_prelogin_stage() == 0);

    /* 2. Explicit basic => NO background & NO pre-login AI stage */
    root_write_file(INSTALL_PROFILE_PATH, basic_ini);
    g_now_ticks += 10000u;
    capyai_fg_delivery_poll();
    assert(g_delivery_pool_creates == 0 && g_delivery_submits == 0);
    assert(capyai_fg_delivery_needs_prelogin_stage() == 0);

    /* 3. Custom without CapyAI => NO background & NO pre-login AI stage */
    root_write_file(INSTALL_PROFILE_PATH, custom_no_ai);
    g_now_ticks += 10000u;
    capyai_fg_delivery_poll();
    assert(g_delivery_pool_creates == 0 && g_delivery_submits == 0);
    assert(capyai_fg_delivery_needs_prelogin_stage() == 0);

    /* 4. Custom WITH CapyAI => NO background worker, pre-login stage required */
    root_write_file(INSTALL_PROFILE_PATH, custom_with_ai);
    g_now_ticks += 10000u;
    capyai_fg_delivery_poll();
    assert(g_delivery_pool_creates == 0 && g_delivery_submits == 0);
    assert(capyai_fg_delivery_needs_prelogin_stage() == 1);

    /* 5. Full install => NO background worker, pre-login stage required until ready */
    root_write_file(INSTALL_PROFILE_PATH, full_ini);
    g_now_ticks += 10000u;
    capyai_fg_delivery_poll();
    assert(g_delivery_pool_creates == 0 && g_delivery_submits == 0);
    assert(capyai_fg_delivery_needs_prelogin_stage() == 1);
    g_store_ready = 1;
    assert(capyai_fg_delivery_needs_prelogin_stage() == 0);
    g_store_ready = 0;
    printf("  ok   synchronous pre-login / zero-background AI delivery gate verified\n");
}

static void test_chat_on_demand_perms_and_txt_lifecycle(void) {
    struct vfs_metadata root_dir = {0u, 0u, 0755u};
    struct vfs_metadata admin_dir = {1000u, 1000u, 0700u};
    struct vfs_metadata bob_dir = {1001u, 1001u, 0700u};
    struct user_record admin_user, bob_user;
    struct capyai_chat_app *app;
    struct vfs_stat st;
    struct file *f;
    char buf[128];
    long n;

    session_set_active(NULL);
    assert(vfs_create("/home", VFS_MODE_DIR, &root_dir) == 0);
    assert(vfs_create("/home/admin", VFS_MODE_DIR, &admin_dir) == 0);
    assert(vfs_create("/home/bob", VFS_MODE_DIR, &bob_dir) == 0);

    memset(&admin_user, 0, sizeof(admin_user));
    strcpy(admin_user.username, "admin");
    strcpy(admin_user.role, "admin");
    admin_user.uid = 1000u;
    admin_user.gid = 1000u;
    strcpy(admin_user.home, "/home/admin");

    memset(&bob_user, 0, sizeof(bob_user));
    strcpy(bob_user.username, "bob");
    strcpy(bob_user.role, "user");
    bob_user.uid = 1001u;
    bob_user.gid = 1001u;
    strcpy(bob_user.home, "/home/bob");

    assert(session_begin(&g_desktop_session, &admin_user, "pt-BR") == 0);
    /* Simulate desktop terminal having drifted to "/" to verify home fallback */
    strcpy(g_desktop_session.cwd, "/");
    session_set_active(&g_desktop_session);
    g_desktop_shell.session = &g_desktop_session;
    g_desktop_shell.running = 1;

    /* Requirement 2: CapyAI runtime is NOT initialized until opened */
    assert(capyai_chat_runtime_is_ready() == 0);
    assert(g_async_init_calls == 0);
    capyai_chat_pump();
    assert(capyai_chat_busy() == 0 && g_async_init_calls == 0);

    assert(capyai_chat_open() == 0);
    assert(capyai_chat_runtime_is_ready() == 1 && g_async_init_calls == 1);
    app = (struct capyai_chat_app *)g_win.user_data;
    assert(app != NULL);
    assert(!app->allow_write && !app->allow_delete && !app->allow_system);

    /* Enable all 3 permission buttons once */
    click_perm_button(0);
    click_perm_button(1);
    click_perm_button(2);
    assert(app->allow_write && app->allow_delete && app->allow_system);

    /* Multi-turn create ("criar um txt" -> clarification -> "notas") */
    send_chat_line("criar um txt");
    assert(app->allow_write && app->allow_delete && app->allow_system);
    assert(app->clarify_kind != 0u);
    send_chat_line("notas");
    assert(app->allow_write && app->allow_delete && app->allow_system);
    assert(vfs_stat_path("/home/admin/notas.txt", &st) == 0 && st.size == 0u);

    /* Multi-turn edit ("editar notas.txt" -> clarification -> "primeira linha") */
    send_chat_line("editar notas.txt");
    assert(app->clarify_kind != 0u);
    send_chat_line("primeira linha");
    assert(vfs_stat_path("/home/admin/notas.txt", &st) == 0 && st.size > 0u);

    /* Direct single-turn edit */
    send_chat_line("editar notas.txt com texto segunda linha");
    f = vfs_open("/home/admin/notas.txt", VFS_OPEN_READ);
    assert(f != NULL);
    memset(buf, 0, sizeof(buf));
    n = vfs_read(f, buf, sizeof(buf) - 1u);
    assert(vfs_close(f) == 0);
    assert(n > 0 && strcmp(buf, "primeira linha\nsegunda linha\n") == 0);

    /* Close window, cold-remount CapyFS v3, re-login as admin, reopen CapyAI */
    g_win.on_close(&g_win);
    session_set_active(NULL);
    cold_remount_v3();
    assert(session_begin(&g_desktop_session, &admin_user, "pt-BR") == 0);
    session_set_active(&g_desktop_session);
    assert(capyai_chat_open() == 0);
    app = (struct capyai_chat_app *)g_win.user_data;
    assert(app->allow_write == 1 && app->allow_delete == 1 &&
           app->allow_system == 1);

    /* Delete notas.txt WITHOUT clicking any permission button again */
    send_chat_line("excluir notas.txt");
    assert(vfs_stat_path("/home/admin/notas.txt", &st) != 0 &&
           vfs_last_error() == VFS_ERR_NOT_FOUND);
    assert(app->allow_write == 1 && app->allow_delete == 1 &&
           app->allow_system == 1);

    /* Switch user to bob: permissions must NOT bleed across users */
    g_win.on_close(&g_win);
    session_set_active(NULL);
    assert(session_begin(&g_desktop_session, &bob_user, "pt-BR") == 0);
    session_set_active(&g_desktop_session);
    assert(capyai_chat_open() == 0);
    app = (struct capyai_chat_app *)g_win.user_data;
    assert(app->allow_write == 0 && app->allow_delete == 0 &&
           app->allow_system == 0);

    /* Multi-step TaskPlan v1 in graphical chat:
     * 1) Without Escrita -> blocked on Confirmar without touching VFS.
     * 2) With Escrita -> proposes 3 steps (no mutation until Confirmar),
     *    then creates folder + file + opens editor on that file. */
    g_sys_dispatch_calls = 0;
    send_chat_line(
        "Crie a pasta projetos, crie projetos/resumo.txt com \"entrega pronta\" e abra o editor");
    assert(app->awaiting_plan_confirm == 1u);
    assert(vfs_stat_path("/home/bob/projetos", &st) != 0);
    send_chat_line("confirmar");
    assert(app->awaiting_plan_confirm == 0u);
    assert(vfs_stat_path("/home/bob/projetos", &st) != 0);
    click_perm_button(0);
    assert(app->allow_write == 1);
    send_chat_line(
        "Crie a pasta projetos, crie projetos/resumo.txt com \"entrega pronta\" e abra o editor");
    assert(app->awaiting_plan_confirm == 1u);
    assert(vfs_stat_path("/home/bob/projetos", &st) != 0);
    send_chat_line("confirmar");
    assert(app->awaiting_plan_confirm == 0u);
    assert(vfs_stat_path("/home/bob/projetos", &st) == 0 &&
           (st.mode & VFS_MODE_DIR) != 0u);
    assert(vfs_stat_path("/home/bob/projetos/resumo.txt", &st) == 0);
    f = vfs_open("/home/bob/projetos/resumo.txt", VFS_OPEN_READ);
    assert(f != NULL);
    memset(buf, 0, sizeof(buf));
    n = vfs_read(f, buf, sizeof(buf) - 1u);
    assert(vfs_close(f) == 0);
    assert(n > 0 && strcmp(buf, "entrega pronta") == 0);
    assert(g_sys_dispatch_calls == 1 && strcmp(g_last_sys_app, "editor") == 0 &&
           strcmp(g_last_sys_target, "projetos/resumo.txt") == 0);

    printf("  ok   on-demand init, persistent per-user perms & .txt create/edit/delete + 3-step TaskPlan v1 verified on CapyFS v3\n");
}

int main(int argc, char **argv) {
    assert(argc == 2);
    printf("[test_capyai_full_profile_and_perms]\n");
    load_trained_model(argv[1]);
    mount_fresh_v3();
    test_delivery_profile_gate();
    test_chat_on_demand_perms_and_txt_lifecycle();
    free(g_model_blob);
    printf("[test_capyai_full_profile_and_perms] all passed\n");
    return 0;
}
