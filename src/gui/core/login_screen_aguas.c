#include "gui/login_screen.h"
#include "arch/x86_64/framebuffer_console.h"
#include "arch/x86_64/kernel_main_internal.h"
#include "arch/x86_64/kernel_runtime_control.h"
#include "arch/x86_64/timebase.h"
#include "auth/session.h"
#include "auth/user.h"
#include "auth/user_home.h"
#include "boot/boot_ui.h"
#include "drivers/acpi/acpi.h"
#include "drivers/input/keyboard_layout.h"
#include "drivers/input/mouse.h"
#include "drivers/rtc/rtc.h"
#include "gui/compositor.h"
#include "gui/compositor_assets_ids.h"
#include "gui/compositor_v2.h"
#include "kernel/module_gate.h"
#include "kernel/scheduler.h"
#include "kernel/task.h"
#include "lang/localization.h"
#include "util/kstring.h"

#include <stddef.h>
#include <stdint.h>

#define LOGIN_MAX_USERS 8u
#define LOGIN_PW_MAX    64u

enum login_hover_target {
  HOV_NONE = 0,
  HOV_THEME = 1,
  HOV_SUBMIT = 2,
  HOV_TTY = 3,
  HOV_REBOOT = 4,
  HOV_SHUTDOWN = 5,
  HOV_USER_BASE = 100
};

struct login_ui_state {
  struct user_record users[LOGIN_MAX_USERS];
  size_t user_count;
  size_t selected_user;
  char password[LOGIN_PW_MAX];
  size_t pw_len;
  char status_msg[96];
  uint32_t status_color;
  char clock_str[16];
  char hostname[32];
  char kbd_layout[16];
  const char *language;
  int hover_id;
  int busy;
};

static struct login_ui_state *g_login_ui = NULL;

static void login_zero_secret(void *ptr, size_t len) {
  volatile uint8_t *p = (volatile uint8_t *)ptr;
  for (size_t i = 0u; i < len; ++i) p[i] = 0u;
}

static void login_draw_centered(struct gui_surface *s, int32_t box_x,
                                uint32_t box_w, int32_t y, uint8_t role,
                                const char *text, uint32_t color) {
  if (!text || !text[0]) return;
  uint32_t tw = comp2_measure_text(role, text);
  int32_t tx = box_x + ((int32_t)box_w - (int32_t)tw) / 2;
  if (tw > box_w) tx = box_x + 8;
  comp2_draw_text_ellipsized(s, NULL, tx, y,
                             box_w > 16u ? box_w - 16u : box_w, role, text,
                             color, 255u);
}

static void login_compute_layout(uint32_t sw, uint32_t sh,
                                 struct gui_rect *out_theme_btn,
                                 struct gui_rect *out_card,
                                 struct gui_rect *out_pw,
                                 struct gui_rect *out_submit,
                                 struct gui_rect *out_dock,
                                 int32_t *out_user_y) {
  out_theme_btn->x = (int32_t)sw - 138;
  out_theme_btn->y = 5;
  out_theme_btn->width = 34u;
  out_theme_btn->height = 22u;

  uint32_t cw = (sw >= 540u) ? 460u : (sw - 40u);
  uint32_t ch = (sh >= 520u) ? 396u : (sh - 120u);
  int32_t cx = (int32_t)((sw - cw) / 2u);
  int32_t cy = (int32_t)((sh - ch) / 2u) - 12;
  if (cy < 44) cy = 44;
  out_card->x = cx;
  out_card->y = cy;
  out_card->width = cw;
  out_card->height = ch;

  int32_t user_y = cy + 174;
  if (out_user_y) *out_user_y = user_y;

  uint32_t row_w = cw > 100u ? (cw - 84u) : cw;
  uint32_t submit_sz = 40u;
  uint32_t pw_w = row_w > (submit_sz + 10u) ? (row_w - submit_sz - 10u) : 180u;
  int32_t row_x = cx + (int32_t)((cw - (pw_w + 10u + submit_sz)) / 2u);
  int32_t pw_y = (g_login_ui && g_login_ui->user_count > 1u) ? (cy + 224)
                                                             : (cy + 204);
  out_pw->x = row_x;
  out_pw->y = pw_y;
  out_pw->width = pw_w;
  out_pw->height = submit_sz;

  out_submit->x = row_x + (int32_t)pw_w + 10;
  out_submit->y = pw_y;
  out_submit->width = submit_sz;
  out_submit->height = submit_sz;

  out_dock->width = 348u;
  out_dock->height = 38u;
  out_dock->x = (int32_t)((sw - out_dock->width) / 2u);
  out_dock->y = (int32_t)(sh > 58u ? sh - 56u : sh - 40u);
}

static void login_paint_scene(struct gui_surface *s) {
  struct login_ui_state *ui = g_login_ui;
  const struct gui_theme_v2 *t2 = comp2_theme();
  if (!ui || !s || !s->pixels) return;

  struct gui_rect topbar = {0, 0, s->width, 32u};
  struct gui_rect kbd_r = {(int32_t)s->width - 190, 5, 44u, 22u};
  struct gui_rect theme_r, card, pw_r, sub_r, dock_r;
  int32_t user_y = 0;
  login_compute_layout(s->width, s->height, &theme_r, &card, &pw_r, &sub_r,
                       &dock_r, &user_y);

  /* Top glass bar */
  comp2_backdrop_blur_region(s, NULL, &topbar, 12u, t2->glass_tint,
                             t2->dark_mode ? 204u : 220u, t2->border_subtle,
                             160u, 0u);
  comp2_draw_icon(s, NULL, 12, 7, 18u, CAPY_ICON_CAPYBARA, t2->text_primary,
                  255u);
  comp2_draw_text(s, NULL, 36, 7, CAPY_FONT_HEADING,
                  ui->hostname[0] ? ui->hostname : "CapyOS", t2->text_primary,
                  255u);

  comp2_fill_rounded_rect(s, NULL, &kbd_r, 8u, t2->card_bg, 190u);
  comp2_stroke_rounded_rect(s, NULL, &kbd_r, 8u, 1u, t2->border_subtle, 150u);
  login_draw_centered(s, kbd_r.x, kbd_r.width, kbd_r.y + 4, CAPY_FONT_CAPTION,
                      ui->kbd_layout[0] ? ui->kbd_layout : "US",
                      t2->text_primary);

  {
    uint32_t tb_bg = (ui->hover_id == HOV_THEME)
                         ? comp2_adjust_brightness(t2->card_bg,
                                                   t2->dark_mode ? 130u : 94u)
                         : t2->card_bg;
    comp2_fill_rounded_rect(s, NULL, &theme_r, 8u, tb_bg, 210u);
    comp2_stroke_rounded_rect(s, NULL, &theme_r, 8u, 1u, t2->border_subtle,
                              150u);
    comp2_draw_icon(s, NULL, theme_r.x + 10, theme_r.y + 4, 14u,
                    t2->dark_mode ? CAPY_ICON_SUN : CAPY_ICON_MOON,
                    t2->text_primary, 255u);
  }
  comp2_draw_text(s, NULL, (int32_t)s->width - 90, 7, CAPY_FONT_BODY,
                  ui->clock_str[0] ? ui->clock_str : "00:00", t2->text_primary,
                  255u);

  /* Main floating frosted card */
  comp2_draw_shadow(s, NULL, &card, 24u, 10, 22u, t2->shadow_rgb, 64u);
  comp2_backdrop_blur_region(s, NULL, &card, 14u, t2->glass_tint,
                             t2->dark_mode ? 208u : 216u, t2->border_strong,
                             205u, 24u);

  /* Avatar gradient disc + vector user icon */
  {
    uint32_t av_sz = 76u;
    struct gui_rect av = {card.x + (int32_t)(card.width - av_sz) / 2,
                          card.y + 28, av_sz, av_sz};
    comp2_fill_rounded_rect_vgrad(s, NULL, &av, av_sz / 2u,
                                  comp2_adjust_brightness(t2->accent, 118u),
                                  comp2_adjust_brightness(t2->accent, 78u),
                                  255u);
    comp2_stroke_rounded_rect(s, NULL, &av, av_sz / 2u, 2u, 0x00FFFFFFu, 150u);
    comp2_draw_icon(s, NULL, av.x + 20, av.y + 20, 36u, CAPY_ICON_USER,
                    0x00FFFFFFu, 255u);
  }

  /* User identity */
  if (ui->user_count > 0u) {
    const struct user_record *cur = &ui->users[ui->selected_user];
    const char *role_lbl =
        kstreq(cur->role, "admin")
            ? localization_select(ui->language, "Administrador", "Administrator",
                                  "Administrador")
            : localization_select(ui->language, "Usu\xc3\xa1rio", "Standard User",
                                  "Usuario");
    login_draw_centered(s, card.x, card.width, card.y + 114, CAPY_FONT_TITLE,
                        cur->username, t2->text_primary);
    login_draw_centered(s, card.x, card.width, card.y + 144, CAPY_FONT_CAPTION,
                        role_lbl, t2->text_secondary);
  }

  /* Multi-user horizontal selector pills */
  if (ui->user_count > 1u) {
    size_t shown = ui->user_count > 4u ? 4u : ui->user_count;
    uint32_t pill_w = 96u;
    uint32_t gap = 8u;
    uint32_t total_w = (uint32_t)shown * pill_w + (uint32_t)(shown - 1u) * gap;
    int32_t px = card.x + (int32_t)((card.width - total_w) / 2u);
    for (size_t i = 0u; i < shown; ++i) {
      struct gui_rect pr = {px + (int32_t)(i * (pill_w + gap)), user_y, pill_w,
                            28u};
      int sel = (i == ui->selected_user);
      int hov = (ui->hover_id == HOV_USER_BASE + (int)i);
      uint32_t bg = sel ? t2->selection_bg
                        : (hov ? t2->card_bg : t2->sidebar_bg);
      comp2_fill_rounded_rect(s, NULL, &pr, 14u, bg, 235u);
      comp2_stroke_rounded_rect(s, NULL, &pr, 14u, sel ? 2u : 1u,
                                sel ? t2->accent : t2->border_subtle, 210u);
      login_draw_centered(s, pr.x, pr.width, pr.y + 6, CAPY_FONT_CAPTION,
                          ui->users[i].username,
                          sel ? t2->selection_fg : t2->text_primary);
    }
  }

  /* Password field */
  comp2_fill_rounded_rect(s, NULL, &pw_r, 12u, t2->card_bg, 240u);
  comp2_stroke_rounded_rect(s, NULL, &pw_r, 12u, 2u, t2->accent, 220u);
  if (ui->pw_len == 0u) {
    const char *ph =
        localization_select(ui->language, "Digite sua senha",
                            "Enter your password", "Escribe tu contrase\xc3\xb1a");
    comp2_draw_text_ellipsized(s, NULL, pw_r.x + 14, pw_r.y + 11,
                               pw_r.width - 24u, CAPY_FONT_BODY, ph,
                               t2->text_secondary, 210u);
  } else {
    size_t dots = ui->pw_len > 17u ? 17u : ui->pw_len;
    for (size_t i = 0u; i < dots; ++i) {
      comp2_draw_circle_aa(s, NULL, pw_r.x + 18 + (int32_t)i * 13,
                           pw_r.y + 20, 4, t2->text_primary, 255u);
    }
  }

  /* Submit circular button */
  {
    uint32_t sbg = (ui->hover_id == HOV_SUBMIT)
                       ? comp2_adjust_brightness(t2->accent, 114u)
                       : t2->accent;
    comp2_fill_rounded_rect(s, NULL, &sub_r, sub_r.width / 2u, sbg, 255u);
    comp2_draw_icon(s, NULL, sub_r.x + 11, sub_r.y + 11, 18u,
                    CAPY_ICON_CHEVRON_RIGHT, 0x00FFFFFFu, 255u);
  }

  /* Error / verifying status */
  if (ui->status_msg[0]) {
    login_draw_centered(s, card.x + 16, card.width - 32u, pw_r.y + 52,
                        CAPY_FONT_BODY, ui->status_msg, ui->status_color);
  }

  /* Shortcut hint */
  login_draw_centered(
      s, card.x + 12, card.width - 24u, card.y + (int32_t)card.height - 28,
      CAPY_FONT_CAPTION,
      localization_select(ui->language,
                          "Enter entrar  \xe2\x80\xa2  Tab usu\xc3\xa1rio  \xe2\x80\xa2  Ctrl+Alt+F1 texto",
                          "Enter sign in  \xe2\x80\xa2  Tab switch user  \xe2\x80\xa2  Ctrl+Alt+F1 text",
                          "Enter entrar  \xe2\x80\xa2  Tab usuario  \xe2\x80\xa2  Ctrl+Alt+F1 texto"),
      t2->text_secondary);

  /* Bottom glass action pill (TTY / Reboot / Shutdown) */
  comp2_backdrop_blur_region(s, NULL, &dock_r, 12u, t2->glass_tint,
                             t2->dark_mode ? 204u : 216u, t2->border_strong,
                             180u, 19u);
  {
    static const uint16_t icons[3] = {CAPY_ICON_TERMINAL, CAPY_ICON_POWER,
                                      CAPY_ICON_POWER};
    const char *labels[3] = {
        "Terminal",
        localization_select(ui->language, "Reiniciar", "Restart", "Reiniciar"),
        localization_select(ui->language, "Desligar", "Shut Down", "Apagar"),
    };
    const int ids[3] = {HOV_TTY, HOV_REBOOT, HOV_SHUTDOWN};
    uint32_t bw = (dock_r.width - 16u) / 3u;
    for (int i = 0; i < 3; ++i) {
      struct gui_rect br = {dock_r.x + 8 + i * (int32_t)bw, dock_r.y + 5,
                            bw - 4u, 28u};
      int hov = (ui->hover_id == ids[i]);
      if (hov) {
        comp2_fill_rounded_rect(s, NULL, &br, 14u,
                                (i == 2) ? t2->danger_bg : t2->selection_bg,
                                235u);
      }
      uint32_t fg = (hov && i == 2) ? 0x00FFFFFFu : t2->text_primary;
      comp2_draw_icon(s, NULL, br.x + 12, br.y + 7, 14u, icons[i],
                      (i == 2 && !hov) ? t2->danger_bg : fg, 255u);
      comp2_draw_text(s, NULL, br.x + 32, br.y + 6, CAPY_FONT_CAPTION,
                      labels[i], fg, 255u);
    }
  }
}

static int login_hit_test(uint32_t sw, uint32_t sh, int32_t mx, int32_t my) {
  struct login_ui_state *ui = g_login_ui;
  struct gui_rect theme_r, card, pw_r, sub_r, dock_r;
  int32_t user_y = 0;
  login_compute_layout(sw, sh, &theme_r, &card, &pw_r, &sub_r, &dock_r,
                       &user_y);

  if (mx >= theme_r.x && mx < theme_r.x + (int32_t)theme_r.width &&
      my >= theme_r.y && my < theme_r.y + (int32_t)theme_r.height) {
    return HOV_THEME;
  }
  if (mx >= sub_r.x && mx < sub_r.x + (int32_t)sub_r.width &&
      my >= sub_r.y && my < sub_r.y + (int32_t)sub_r.height) {
    return HOV_SUBMIT;
  }
  if (ui && ui->user_count > 1u) {
    size_t shown = ui->user_count > 4u ? 4u : ui->user_count;
    uint32_t pill_w = 96u;
    uint32_t gap = 8u;
    uint32_t total_w = (uint32_t)shown * pill_w + (uint32_t)(shown - 1u) * gap;
    int32_t px = card.x + (int32_t)((card.width - total_w) / 2u);
    for (size_t i = 0u; i < shown; ++i) {
      int32_t rx = px + (int32_t)(i * (pill_w + gap));
      if (mx >= rx && mx < rx + (int32_t)pill_w && my >= user_y &&
          my < user_y + 28) {
        return HOV_USER_BASE + (int)i;
      }
    }
  }
  {
    const int ids[3] = {HOV_TTY, HOV_REBOOT, HOV_SHUTDOWN};
    uint32_t bw = (dock_r.width - 16u) / 3u;
    for (int i = 0; i < 3; ++i) {
      int32_t bx = dock_r.x + 8 + i * (int32_t)bw;
      if (mx >= bx && mx < bx + (int32_t)(bw - 4u) && my >= dock_r.y + 5 &&
          my < dock_r.y + 33) {
        return ids[i];
      }
    }
  }
  return HOV_NONE;
}

static int login_try_auth(struct login_ui_state *ui,
                          struct session_context *session) {
  struct user_record rec;
  if (!ui || ui->user_count == 0u) return -1;
  if (ui->pw_len == 0u) {
    kstrcpy(ui->status_msg, sizeof(ui->status_msg),
            localization_select(ui->language, "Digite sua senha.",
                                "Enter your password.",
                                "Ingresa tu contrase\xc3\xb1a."));
    ui->status_color = comp2_theme()->warning_fg;
    return -1;
  }
  ui->password[ui->pw_len] = '\0';
  kstrcpy(ui->status_msg, sizeof(ui->status_msg),
          localization_select(ui->language, "Entrando...", "Signing in...",
                              "Iniciando sesi\xc3\xb3n..."));
  ui->status_color = comp2_theme()->accent;
  compositor_invalidate_all();
  compositor_render();
  {
    struct mouse_state ms;
    mouse_get_state(&ms);
    compositor_render_cursor(ms.x, ms.y);
  }
  int rc = userdb_authenticate_with_policy(
      ui->users[ui->selected_user].username, ui->password, &rec);
  login_zero_secret(ui->password, sizeof(ui->password));
  ui->pw_len = 0u;
  if (rc == USERDB_AUTH_OK) {
    (void)user_home_prepare(rec.home, rec.uid, rec.gid);
    session_begin(session, &rec, ui->language);
    return 0;
  }
  if (rc == USERDB_AUTH_LOCKED) {
    kstrcpy(ui->status_msg, sizeof(ui->status_msg),
            localization_select(ui->language,
                                "Conta bloqueada temporariamente.",
                                "Account temporarily locked.",
                                "Cuenta bloqueada temporalmente."));
    ui->status_color = comp2_theme()->warning_fg;
  } else {
    kstrcpy(ui->status_msg, sizeof(ui->status_msg),
            localization_select(ui->language, "Senha incorreta.",
                                "Incorrect password.",
                                "Contrase\xc3\xb1a incorrecta."));
    ui->status_color = comp2_theme()->danger_bg;
  }
  return -1;
}

int gui_login_screen_available(const struct system_settings *settings) {
  (void)settings;
#if defined(UNIT_TEST) || defined(CAPYOS_MEDIA_PLAYER_SMOKE) || \
    defined(CAPYOS_ANTIFREEZE_SMOKE) || defined(CAPYOS_COMPOSITOR_V2_SMOKE) || \
    defined(CAPYOS_DESKTOP_LOAD_SMOKE)
  return 0;
#else
  if (!kernel_module_desktop_session_available()) return 0;
  if (x64_kernel_recovery_maintenance_active()) return 0;
  if (!kernel_desktop_get_fb()) return 0;
  if (kernel_desktop_get_width() < 640u || kernel_desktop_get_height() < 480u)
    return 0;
  return 1;
#endif
}

int gui_login_screen_run(struct session_context *session,
                         const struct system_settings *settings,
                         const char *language) {
  if (!session || !gui_login_screen_available(settings)) return -1;

  struct login_ui_state ui;
  login_zero_secret(&ui, sizeof(ui));
  if (userdb_list_users(ui.users, LOGIN_MAX_USERS, &ui.user_count) != 0 ||
      ui.user_count == 0u) {
    return -1;
  }
  ui.language = (language && language[0]) ? language : "en";
  if (settings) {
    kstrcpy(ui.hostname, sizeof(ui.hostname), settings->hostname);
    kstrcpy(ui.kbd_layout, sizeof(ui.kbd_layout), settings->keyboard_layout);
  }
  struct rtc_time rtc;
  if (rtc_try_read(&rtc)) {
    rtc_format_time(&rtc, ui.clock_str, sizeof(ui.clock_str));
  } else {
    kstrcpy(ui.clock_str, sizeof(ui.clock_str), "00:00");
  }

  uint32_t *fb = kernel_desktop_get_fb();
  uint32_t sw = kernel_desktop_get_width();
  uint32_t sh = kernel_desktop_get_height();
  uint32_t pitch = kernel_desktop_get_pitch();

  boot_ui_splash_dismiss();
  fbcon_set_visual_muted(1);

  g_login_ui = &ui;
  compositor_init(fb, sw, sh, pitch);
  mouse_ps2_init();
  mouse_set_bounds((int32_t)sw, (int32_t)sh);
  mouse_set_position((int32_t)(sw / 2u), (int32_t)(sh / 2u));
  system_platform_apply_theme(
      (settings && settings->theme[0]) ? settings->theme : "aguas-claro");
  system_platform_sync_theme(settings);
  compositor_set_desktop_callback(login_paint_scene);
  compositor_invalidate_all();
  compositor_render();
  {
    struct mouse_state ms;
    mouse_get_state(&ms);
    compositor_render_cursor(ms.x, ms.y);
  }

  int result = -1;
  int esc_state = 0;
  uint8_t prev_btn = 0u;
  uint32_t tick_div = 0u;
  uint64_t last_frame_us = 0u;

  while (result == -1) {
    uint64_t now_us = x64_timebase_now_us();
    if (last_frame_us != 0u && now_us >= last_frame_us &&
        now_us - last_frame_us < 1000u) {
      if (scheduler_running() && task_current()) task_yield();
      __asm__ volatile("pause");
      continue;
    }
    last_frame_us = now_us;

    int need_redraw = 0;
    int left_clicked = 0;
    struct mouse_state ms;
    struct mouse_event mev;
    x64_kernel_runtime_poll_background();
    mouse_ps2_poll();
    while (mouse_poll(&mev) == 0) {
      if ((mev.changed & MOUSE_BUTTON_LEFT) &&
          (mev.buttons & MOUSE_BUTTON_LEFT)) {
        left_clicked = 1;
      }
    }
    mouse_get_state(&ms);
    int hov = login_hit_test(sw, sh, ms.x, ms.y);
    if (hov != ui.hover_id) {
      ui.hover_id = hov;
      need_redraw = 1;
    }
    if (left_clicked ||
        ((ms.buttons & MOUSE_BUTTON_LEFT) && !(prev_btn & MOUSE_BUTTON_LEFT))) {
      if (hov == HOV_THEME) {
        comp2_set_dark_mode(!comp2_theme()->dark_mode);
        need_redraw = 1;
      } else if (hov == HOV_SUBMIT) {
        if (login_try_auth(&ui, session) == 0) {
          result = 0;
          break;
        }
        need_redraw = 1;
      } else if (hov == HOV_TTY) {
        result = -2;
        break;
      } else if (hov == HOV_REBOOT) {
        acpi_reboot();
      } else if (hov == HOV_SHUTDOWN) {
        acpi_shutdown();
      } else if (hov >= HOV_USER_BASE &&
                 hov < HOV_USER_BASE + (int)ui.user_count) {
        ui.selected_user = (size_t)(hov - HOV_USER_BASE);
        ui.status_msg[0] = '\0';
        need_redraw = 1;
      }
    }
    prev_btn = ms.buttons;

    char ch = 0;
    while (kernel_input_trygetc(&ch)) {
      uint8_t uc = (uint8_t)ch;
      if (esc_state == 2) {
        esc_state = 0;
        if (ui.user_count > 1u && (ch == 'C' || ch == 'D')) {
          if (ch == 'C') ui.selected_user = (ui.selected_user + 1u) % ui.user_count;
          else ui.selected_user = (ui.selected_user + ui.user_count - 1u) % ui.user_count;
          ui.status_msg[0] = '\0';
          need_redraw = 1;
        }
        continue;
      }
      if (esc_state == 1) {
        esc_state = (ch == '[') ? 2 : 0;
        continue;
      }
      if (uc == KEY_TTY_FALLBACK) {
        result = -2;
        break;
      }
      if (ch == 0x1B) {
        esc_state = 1;
        continue;
      }
      if (ch == '\t') {
        if (ui.user_count > 1u) {
          ui.selected_user = (ui.selected_user + 1u) % ui.user_count;
          ui.status_msg[0] = '\0';
          need_redraw = 1;
        }
        continue;
      }
      if (ch == '\r' || ch == '\n') {
        if (login_try_auth(&ui, session) == 0) {
          result = 0;
          break;
        }
        need_redraw = 1;
        break;
      }
      if (ch == '\b' || uc == 0x7Fu) {
        if (ui.pw_len > 0u) {
          ui.password[--ui.pw_len] = '\0';
          ui.status_msg[0] = '\0';
          need_redraw = 1;
        }
        continue;
      }
      if (uc >= 0x20u && uc <= 0x7Eu && ui.pw_len + 1u < LOGIN_PW_MAX) {
        ui.password[ui.pw_len++] = ch;
        ui.password[ui.pw_len] = '\0';
        ui.status_msg[0] = '\0';
        need_redraw = 1;
      }
    }
    if (result != -1) break;

    if ((++tick_div & 0x3FFu) == 0u) {
      char new_clk[16];
      if (rtc_try_read(&rtc)) {
        rtc_format_time(&rtc, new_clk, sizeof(new_clk));
        if (!kstreq(new_clk, ui.clock_str)) {
          kstrcpy(ui.clock_str, sizeof(ui.clock_str), new_clk);
          need_redraw = 1;
        }
      }
    }

    if (need_redraw || compositor_needs_render()) {
      compositor_invalidate_all();
      compositor_render();
    }
    if (compositor_cursor_needs_render(ms.x, ms.y)) {
      compositor_render_cursor(ms.x, ms.y);
    }
    if (scheduler_running() && task_current()) task_yield();
    __asm__ volatile("pause");
  }

  login_zero_secret(ui.password, sizeof(ui.password));
  compositor_set_desktop_callback(NULL);
  compositor_shutdown();
  g_login_ui = NULL;
  if (result != 0) {
    fbcon_set_visual_muted(0);
    fbcon_clear_view();
  }
  return result;
}
