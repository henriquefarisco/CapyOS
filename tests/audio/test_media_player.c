/* Exercise the actual CapyUI player callbacks; fake only audio/window edges. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../../CapyUI/src/apps/media_player.c"

static struct audio_service_status mock_audio;
static int presets_available;
int vfs_stat_path(const char *path, struct vfs_stat *st) {
    if (!presets_available || strncmp(path, "/Music/", 7)) return VFS_ERR_NOT_FOUND;
    *st = (struct vfs_stat){.mode = VFS_MODE_FILE, .size = 100};
    return VFS_OK;
}
static struct gui_window mock_window;
static uint32_t pixels[540u * 390u];
static struct font mock_font;
static struct gui_theme_palette mock_theme = {.accent = 0x123456, .accent_alt = 0x654321};
static unsigned plays, stops, invalidations;
static uint16_t mock_left, mock_right;
int audio_service_get_app_levels(uint32_t app, uint16_t *left, uint16_t *right) {
    assert(app == MEDIA_PLAYER_APP_ID);
    *left = mock_left; *right = mock_right; return 0;
}
static const char *fail_path;
static char played_path[256];
static unsigned load_polls;

size_t kstrlen(const char *s) { return strlen(s); }
void kstrcpy(char *dst, size_t size, const char *src) { snprintf(dst, size, "%s", src); }
int kstreq(const char *a, const char *b) { return strcmp(a, b) == 0; }
void kmemzero(void *p, size_t size) { memset(p, 0, size); }
const char *app_current_language(void) { return "en"; }
const char *localization_select(const char *language, const char *pt, const char *en, const char *es) {
    (void)language; (void)pt; (void)es; return en;
}
const struct font *font_default(void) { return &mock_font; }
void font_draw_string(struct gui_surface *s, const struct font *f, int32_t x,
                       int32_t y, const char *text, uint32_t color) {
    (void)s; (void)f; (void)x; (void)y; (void)text; (void)color;
}
const struct gui_theme_palette *compositor_theme(void) { return &mock_theme; }
static struct gui_theme_v2 mock_theme_v2 = {.shell_mode = CAPY_SHELL_CLASSIC};
const struct gui_theme_v2 *comp2_theme(void) { return &mock_theme_v2; }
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
uint32_t comp2_adjust_brightness(uint32_t rgb, uint32_t pct_100) {
    (void)pct_100; return rgb;
}
void comp2_draw_circle_aa(struct gui_surface *d, const struct gui_rect *c,
                          int32_t cx, int32_t cy, int32_t rad,
                          uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)cx; (void)cy; (void)rad; (void)col; (void)a;
}
void comp2_draw_shadow(struct gui_surface *d, const struct gui_rect *c,
                       const struct gui_rect *r, uint32_t rad, int32_t dy,
                       uint32_t br, uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)r; (void)rad; (void)dy; (void)br; (void)col; (void)a;
}
void comp2_draw_icon(struct gui_surface *d, const struct gui_rect *c,
                     int32_t x, int32_t y, uint32_t sz, uint16_t id,
                     uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)x; (void)y; (void)sz; (void)id; (void)col; (void)a;
}
void comp2_draw_app_plaque(struct gui_surface *d, const struct gui_rect *c,
                           int32_t x, int32_t y, uint32_t sz, uint8_t id,
                           uint8_t a) {
    (void)d; (void)c; (void)x; (void)y; (void)sz; (void)id; (void)a;
}
void comp2_draw_line_aa(struct gui_surface *d, const struct gui_rect *c,
                        int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                        uint32_t col, uint8_t a) {
    (void)d; (void)c; (void)x0; (void)y0; (void)x1; (void)y1;
    (void)col; (void)a;
}
uint32_t comp2_measure_text(uint8_t role, const char *utf8) {
    (void)role; return utf8 ? (uint32_t)strlen(utf8) * 8u : 0u;
}
void kbuf_append(char *dst, size_t dst_size, const char *src) {
    if (!dst || !src || dst_size == 0) return;
    size_t len = strlen(dst);
    if (len + 1u >= dst_size) return;
    snprintf(dst + len, dst_size - len, "%s", src);
}
void kbuf_append_u32(char *dst, size_t dst_size, uint32_t value) {
    if (!dst || dst_size == 0) return;
    size_t len = strlen(dst);
    if (len + 1u >= dst_size) return;
    snprintf(dst + len, dst_size - len, "%u", (unsigned)value);
}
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
struct gui_window *compositor_create_window(const char *title, int32_t x, int32_t y,
                                            uint32_t w, uint32_t h) {
    (void)title; (void)x; (void)y;
    assert(w == 540 && h == 390);
    mock_window.id = 1;
    mock_window.surface.width = w; mock_window.surface.height = h;
    mock_window.surface.pitch = w * 4; mock_window.surface.pixels = pixels;
    return &mock_window;
}
void compositor_show_window(uint32_t id) { assert(id == 1); }
void compositor_focus_window(uint32_t id) { assert(id == 1); }
void compositor_invalidate(uint32_t id) { assert(id == 1); ++invalidations; }
static struct gui_rect damage;
void compositor_invalidate_rect(uint32_t id, struct gui_rect *rect) {
    assert(id == 1 && rect && rect->width == mock_window.surface.width);
    damage = *rect;
    ++invalidations;
}
void fm_pick_audio(struct gui_window *win) { (void)win; }
void fm_picker_detach(struct gui_window *win) { (void)win; }
void file_activity_note(const char *path, enum file_event event) { (void)path; (void)event; }
static int paused;
int audio_service_set_paused(uint32_t app, uint64_t id, int pause) {
    assert(app == MEDIA_PLAYER_APP_ID && id == mock_audio.playback_id);
    paused = pause;
    return 0;
}
int audio_service_get_status(struct audio_service_status *out) { *out = mock_audio; return 0; }
int audio_service_play_wav_file(uint32_t app, const char *path) {
    ++plays;
    if (fail_path && !strcmp(path, fail_path)) return -1;
    snprintf(played_path, sizeof(played_path), "%s", path);
    ++mock_audio.playback_id; mock_audio.active_app_id = app;
    mock_audio.playing = 1; mock_audio.completed = 0; mock_audio.last_error = 0;
    mock_audio.played_frames = 0; mock_audio.source_frames = 100;
    return 0;
}
static uint64_t successor_id;
void audio_service_expect_next(uint64_t id) { successor_id = id; }
uint32_t audio_service_queue_file(uint32_t app, const char *path) {
    if (audio_service_play_wav_file(app, path) != 0) return 0;
    return (uint32_t)mock_audio.playback_id;
}
int audio_service_file_result(uint32_t ticket, uint64_t *playback_id) {
    if (load_polls) { --load_polls; return 0; }
    if (ticket != mock_audio.playback_id) return -1;
    *playback_id = ticket;
    return 1;
}
void audio_service_cancel_file(uint32_t ticket) { (void)ticket; }
int audio_service_play_test_tone(uint32_t app) { return audio_service_play_wav_file(app, "tone"); }
int audio_service_set_global_volume(uint16_t volume) { mock_audio.global_volume = volume; return 0; }
void audio_service_stop(void) { ++stops; mock_audio.playing = mock_audio.completed = 0; mock_audio.active_app_id = 0; }

static void reset_player(void) {
    memset(&g_media, 0, sizeof(g_media)); memset(&mock_audio, 0, sizeof(mock_audio));
    mock_audio.global_volume = 1000; plays = stops = invalidations = 0; fail_path = NULL;
    mock_left = mock_right = 0;
    assert(media_player_open_path("/a.wav") == 0);
    media_player_poll();
    assert(media_player_enqueue("/b.wav") == 0);
    assert(successor_id == mock_audio.playback_id);
}
static void eof(void) {
    mock_audio.playing = 0; mock_audio.active_app_id = 0;
    mock_audio.completed = 1; mock_audio.played_frames = 100;
}
int main(void) {
    reset_player();
    mock_window.on_key(&mock_window, ' ', 0);
    assert(paused && g_media.auto_advance && plays == 1 && !stops);
    mock_window.on_key(&mock_window, ' ', 0);
    assert(!paused && plays == 1 && !stops);
    assert(media_player_enqueue("/c.wav") == 0); /* Selection != playing track. */
    mock_audio.played_frames = 50;
    media_player_poll();
    assert(g_media.progress == 50 && plays == 1);
    assert(damage.y == 298 && damage.height == 6);
    unsigned before = invalidations;
    media_player_poll(); assert(invalidations == before);
    mp_paint(&mock_window);
    assert(pixels[298u * 540u + 14u] == mock_theme.accent);
    assert(pixels[298u * 540u + 300u] == mock_theme.accent_alt);
    eof(); media_player_poll();
    assert(plays == 2 && !strcmp(played_path, "/b.wav") && g_media.progress == 0);
    media_player_poll(); assert(plays == 2);
    eof(); media_player_poll(); assert(plays == 3 && !strcmp(played_path, "/c.wav"));
    eof(); media_player_poll(); media_player_poll();
    assert(plays == 3 && !g_media.auto_advance && g_media.progress == 100);
    assert(!strcmp(g_media.status, "Playlist completed"));

    reset_player(); mp_mouse(&mock_window, 190, 270, 1);
    assert(stops == 1 && !g_media.auto_advance);
    eof(); media_player_poll(); assert(plays == 1);

    reset_player(); ++mock_audio.playback_id; mock_audio.active_app_id = 42;
    media_player_poll(); mp_close(&mock_window);
    assert(!g_media.auto_advance && stops == 0 && mock_audio.playing);

    reset_player(); fail_path = "/b.wav";
    eof(); media_player_poll(); media_player_poll();
    assert(plays == 2 && !g_media.auto_advance);

    reset_player(); mock_audio.last_error = -5; mock_audio.playing = 0;
    media_player_poll(); assert(plays == 1 && !g_media.auto_advance);
    assert(media_player_smoke_roundtrip() == 0);
    reset_player();
    mock_left = 16384; mock_right = 32768;
    before = invalidations;
    media_player_poll(); assert(invalidations == before + 1);
    media_player_poll(); assert(invalidations == before + 1);
    mp_paint(&mock_window);
    assert(damage.y == 354 && damage.height == 22);
    assert(pixels[354u * 540u + 269u] == mock_theme.accent);
    assert(pixels[354u * 540u + 270u] == mock_theme.accent_alt);
    assert(pixels[370u * 540u + 511u] == mock_theme.accent);
    mock_right = 65535; media_player_poll(); mp_paint(&mock_window);
    assert(pixels[370u * 540u + 512u] == mock_theme.window_bg);
    mp_stop_owned();
    assert(!g_media.level_left && !g_media.level_right);
    media_player_poll(); assert(!g_media.level_left && !g_media.level_right);
    reset_player(); mock_left = 100; mock_right = 200;
    media_player_poll(); ++mock_audio.playback_id;
    media_player_poll(); assert(!g_media.level_left && !g_media.level_right);
    mp_close(&mock_window);
    memset(&g_media, 0, sizeof(g_media));
    presets_available = 1;
    unsigned preset_plays = plays;
    media_player_open();
    assert(g_media.count == 3 && g_media.selected == 0 && plays == preset_plays);
    assert(!strcmp(g_media.queue[0], "/Music/Capy Acoustic.ogg"));
    media_player_open(); assert(g_media.count == 3);

    load_polls = 3;
    assert(mp_play_selected() == 0);
    assert(!strcmp(g_media.status, "Loading audio"));
    for (unsigned i = 0; i < 3; ++i) {
        media_player_poll();
        assert(g_media.request && !g_media.auto_advance);
    }
    media_player_poll();
    assert(!g_media.request && g_media.auto_advance);
    assert(successor_id == mock_audio.playback_id);
    puts("[media-player] playlist/progress/ownership/presets ok");
    return 0;
}
