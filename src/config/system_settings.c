/* system_settings.c: settings load/save, config file I/O, update catalog. */
#include "internal/config_internal.h"

/* ---- validate_theme (forward) ---- */
static const char *validate_theme(const char *input) {
  if (!input || cstring_length(input) == 0) {
    return "aguas-claro";
  }
  if (strings_equal(input, "aguas-claro") ||
      strings_equal(input, "aguas-escuro") ||
      strings_equal(input, "aguas-buriti")) {
    return input;
  }
  if (strings_equal(input, "capyos-dark")) {
    return "aguas-escuro";
  }
  if (strings_equal(input, "love") || strings_equal(input, "rosa") ||
      strings_equal(input, "pink")) {
    return "love";
  }
  if (strings_equal(input, "capyos") || strings_equal(input, "CAPYOS") ||
      strings_equal(input, "ocean") || strings_equal(input, "forest") ||
      strings_equal(input, "high-contrast") ||
      strings_equal(input, "classic") ||
      strings_equal(input, "classic-modern")) {
    return strings_equal(input, "CAPYOS") ? "capyos" : input;
  }
  return "aguas-claro";
}

/* ---- settings defaults ---- */
static void system_settings_set_defaults(struct system_settings *settings) {
  if (!settings) {
    return;
  }
  memory_zero(settings, sizeof(*settings));
  cstring_copy(settings->hostname, sizeof(settings->hostname), "capyos-node");
  cstring_copy(settings->theme, sizeof(settings->theme), "aguas-claro");
  cstring_copy(settings->keyboard_layout, sizeof(settings->keyboard_layout),
               g_boot_default_keyboard_layout);
  cstring_copy(settings->language, sizeof(settings->language),
               g_boot_default_language);
  cstring_copy(settings->update_channel, sizeof(settings->update_channel),
               system_update_channel_or_default(NULL));
  cstring_copy(settings->network_mode, sizeof(settings->network_mode),
               system_network_mode_or_default(NULL));
  cstring_copy(settings->service_target, sizeof(settings->service_target),
               system_service_target_or_default(NULL));
  settings->ipv4_addr = 0;
  settings->ipv4_mask = 0;
  settings->ipv4_gateway = 0;
  settings->ipv4_dns = 0;
  settings->splash_enabled = 1;
  settings->diagnostics_enabled = 0;
  cstring_copy(settings->browser_homepage, sizeof(settings->browser_homepage),
               "https://wikipedia.org");
  cstring_copy(settings->wallpaper, sizeof(settings->wallpaper), "igarape");
  settings->accent_color = 0x00006B60u;
  settings->reduce_transparency = 0u;
  settings->reduce_motion = 0u;
  settings->max_performance = 0u;
  settings->shell_mode = 0u;
  settings->brightness_pct = 100u;
  settings->volume_pct = 85u;
  settings->dark_mode = 0u;
  settings->dock_magnification = 1u;
  settings->display_width = 0u;
  settings->display_height = 0u;
  for (size_t i = 0; i < sizeof(settings->dock_pins); ++i) {
    settings->dock_pins[i] = (i < 10u) ? (uint8_t)i : 0xFFu;
  }
}

/* ---- config line parser ---- */
static int config_line_equals(const char *line, size_t len, const char *key,
                              const char *value) {
  size_t klen = cstring_length(key);
  size_t vlen = value ? cstring_length(value) : 0;
  if (len < klen + 1) {
    return 0;
  }
  for (size_t i = 0; i < klen; ++i) {
    if (line[i] != key[i]) {
      return 0;
    }
  }
  if (line[klen] != '=') {
    return 0;
  }
  size_t val_start = klen + 1;
  size_t val_len = len - val_start;
  if (val_len != vlen) {
    return 0;
  }
  for (size_t i = 0; i < vlen; ++i) {
    if (line[val_start + i] != value[i]) {
      return 0;
    }
  }
  return 1;
}

/* ---- update file helpers ---- */
static int system_update_ensure_file(const char *path) {
  struct dentry *d = NULL;
  struct vfs_metadata meta;
  if (!path) {
    return -1;
  }
  if (vfs_lookup(path, &d) == 0 && d) {
    if (d->refcount) {
      d->refcount--;
    }
    return 0;
  }
  if (vfs_create(path, VFS_MODE_FILE, NULL) != 0) {
    return -1;
  }
  meta.uid = 0;
  meta.gid = 0;
  meta.perm = 0644;
  vfs_set_metadata(path, &meta);
  return 0;
}

static void system_update_remote_manifest_url(const char *channel, char *out,
                                              size_t out_size) {
  if (!out || out_size == 0) {
    return;
  }
  out[0] = '\0';
#if defined(CAPYOS_UPDATE_LAB_MANIFEST_URL)
  /* Lab gate only (see CAPYOS_UPDATE_LAB_TRUST_KEY_HEX): pins the catalog at a
   * hermetic host endpoint so the signed A/B cycle needs no public release. */
  (void)channel;
  config_buffer_append(out, out_size, CAPYOS_UPDATE_LAB_MANIFEST_URL);
  return;
#endif
  if (strings_equal(system_update_channel_or_default(channel), "develop")) {
    config_buffer_append(out, out_size,
                         "https://raw.githubusercontent.com/henriquefarisco/"
                         "CapyOS/");
    config_buffer_append(out, out_size, "refs/heads/");
    config_buffer_append(out, out_size,
                         system_update_branch_for_channel(channel));
    config_buffer_append(out, out_size, "/system/update/latest.ini");
  } else {
    config_buffer_append(out, out_size,
                         "https://github.com/henriquefarisco/CapyOS/"
                         "releases/latest/download/latest.ini");
  }
}

/* ---- update catalog ---- */
int system_prepare_update_catalog(void) {
  char repo_defaults[512];
  char remote_manifest[192];
  struct vfs_stat st;
  const char *channel = system_update_channel_or_default(NULL);

  if (config_ensure_directory("/system") != 0 ||
      config_ensure_directory("/system/update") != 0 ||
      config_ensure_directory("/system/update/cache") != 0 ||
      config_ensure_directory("/system/update/staged") != 0) {
    return -1;
  }
  if (vfs_stat_path("/system/update/repository.ini", &st) == 0) {
    return 0;
  }
  system_update_remote_manifest_url(channel, remote_manifest,
                                    sizeof(remote_manifest));
  repo_defaults[0] = '\0';
  config_buffer_append(repo_defaults, sizeof(repo_defaults), "channel=");
  config_buffer_append(repo_defaults, sizeof(repo_defaults), channel);
  config_buffer_append(repo_defaults, sizeof(repo_defaults), "\nbranch=");
  config_buffer_append(repo_defaults, sizeof(repo_defaults),
                       system_update_branch_for_channel(channel));
  config_buffer_append(repo_defaults, sizeof(repo_defaults), "\nsource=");
  config_buffer_append(repo_defaults, sizeof(repo_defaults),
                       "github:henriquefarisco/CapyOS");
  config_buffer_append(repo_defaults, sizeof(repo_defaults), "\nmanifest=");
  config_buffer_append(repo_defaults, sizeof(repo_defaults),
                       system_update_manifest_for_channel(channel));
  config_buffer_append(repo_defaults, sizeof(repo_defaults),
                       "\nremote_manifest=");
  config_buffer_append(repo_defaults, sizeof(repo_defaults), remote_manifest);
  config_buffer_append(repo_defaults, sizeof(repo_defaults), "\n");
  if (config_write_text_file("/system/update/repository.ini", repo_defaults) !=
      0) {
    return -1;
  }
  if (system_update_ensure_file("/system/update/latest.ini") != 0 ||
      system_update_ensure_file("/system/update/staged.ini") != 0 ||
      system_update_ensure_file("/system/update/state.ini") != 0) {
    return -1;
  }
  return 0;
}

/* ---- verify config file ---- */
int config_verify_config_file(const char *hostname, const char *theme,
                              const char *keyboard, const char *language,
                              const char *update_channel,
                              const char *network_mode,
                              const char *service_target, int splash_enabled,
                              uint32_t ipv4_addr, uint32_t ipv4_mask,
                              uint32_t ipv4_gateway, uint32_t ipv4_dns) {
  const char *splash_value = splash_enabled ? "enabled" : "disabled";
  const char *keyboard_value = keyboard ? keyboard : "us";
  const char *language_value = system_language_or_default(language);
  const char *update_channel_value =
      system_update_channel_or_default(update_channel);
  const char *network_mode_value = system_network_mode_or_default(network_mode);
  const char *service_target_value =
      system_service_target_or_default(service_target);
  char ipv4_text[16];
  char mask_text[16];
  char gateway_text[16];
  char dns_text[16];
  struct file *f = vfs_open("/system/config.ini", VFS_OPEN_READ);
  if (!f) {
    vga_write("Falha ao reabrir configuracao em /system/config.ini.\n");
    return -1;
  }
  /* Etapa F4 homepage (2026-05-03): bump de 384 -> 1024 para que
   * a linha `browser_homepage=...` (ate ~280 bytes) nao corte o
   * tail do arquivo durante o re-read pos-save. Verifier ignora
   * a linha do homepage (verifica apenas os campos legados), mas
   * precisa que o read inteiro caiba para nao perder os campos
   * que podem aparecer DEPOIS no arquivo no futuro. */
  char buffer[1024];
  long read = vfs_read(f, buffer, sizeof(buffer) - 1);
  vfs_close(f);
  if (read <= 0) {
    vga_write("Arquivo de configuracao vazio ou inacessivel.\n");
    return -1;
  }
  buffer[read] = '\0';

  int hostname_ok = 0, theme_ok = 0, keyboard_ok = 0, language_ok = 0;
  int update_channel_ok = 0, network_mode_ok = 0, service_target_ok = 0;
  int splash_ok = 0, ipv4_ok = 0, mask_ok = 0, gateway_ok = 0, dns_ok = 0;

  system_ipv4_to_string(ipv4_addr, ipv4_text);
  system_ipv4_to_string(ipv4_mask, mask_text);
  system_ipv4_to_string(ipv4_gateway, gateway_text);
  system_ipv4_to_string(ipv4_dns, dns_text);

  size_t start = 0;
  for (size_t i = 0; i <= (size_t)read; ++i) {
    if (i == (size_t)read || buffer[i] == '\n') {
      size_t len = i - start;
      if (len > 0) {
        if (!hostname_ok &&
            config_line_equals(&buffer[start], len, "hostname", hostname)) {
          hostname_ok = 1;
        } else if (!theme_ok &&
                   config_line_equals(&buffer[start], len, "theme", theme)) {
          theme_ok = 1;
        } else if (!keyboard_ok &&
                   config_line_equals(&buffer[start], len, "keyboard",
                                      keyboard_value)) {
          keyboard_ok = 1;
        } else if (!language_ok &&
                   config_line_equals(&buffer[start], len, "language",
                                      language_value)) {
          language_ok = 1;
        } else if (!update_channel_ok &&
                   config_line_equals(&buffer[start], len, "update_channel",
                                      update_channel_value)) {
          update_channel_ok = 1;
        } else if (!network_mode_ok &&
                   config_line_equals(&buffer[start], len, "network_mode",
                                      network_mode_value)) {
          network_mode_ok = 1;
        } else if (!service_target_ok &&
                   config_line_equals(&buffer[start], len, "service_target",
                                      service_target_value)) {
          service_target_ok = 1;
        } else if (!splash_ok && config_line_equals(&buffer[start], len,
                                                    "splash", splash_value)) {
          splash_ok = 1;
        } else if (!ipv4_ok &&
                   config_line_equals(&buffer[start], len, "ipv4", ipv4_text)) {
          ipv4_ok = 1;
        } else if (!mask_ok &&
                   config_line_equals(&buffer[start], len, "mask", mask_text)) {
          mask_ok = 1;
        } else if (!gateway_ok &&
                   config_line_equals(&buffer[start], len, "gateway",
                                      gateway_text)) {
          gateway_ok = 1;
        } else if (!dns_ok &&
                   config_line_equals(&buffer[start], len, "dns", dns_text)) {
          dns_ok = 1;
        }
      }
      start = i + 1;
    }
  }

  if (!hostname_ok || !theme_ok || !keyboard_ok || !language_ok ||
      !update_channel_ok || !network_mode_ok || !service_target_ok ||
      !splash_ok || !ipv4_ok || !mask_ok || !gateway_ok || !dns_ok) {
    vga_write("Falha ao validar conteudo de /system/config.ini.\n");
    return -1;
  }
  return 0;
}

/* ---- write settings file ---- */
int config_write_settings_file(const struct system_settings *settings) {
  if (!settings) {
    return -1;
  }
  if (config_ensure_directory("/system") != 0) {
    return -1;
  }

  const char *splash_value = settings->splash_enabled ? "enabled" : "disabled";
  const char *service_target_value =
      system_service_target_or_default(settings->service_target);
  char ipv4_text[16], mask_text[16], gateway_text[16], dns_text[16];
  /* Etapa F4 homepage (2026-05-03): bump de 512 -> 1024 para
   * acomodar `browser_homepage=` + URL ate 255 chars sem perder
   * truncation safety dos demais campos. */
  char config_buffer[1536];
  config_buffer[0] = '\0';
  system_ipv4_to_string(settings->ipv4_addr, ipv4_text);
  system_ipv4_to_string(settings->ipv4_mask, mask_text);
  system_ipv4_to_string(settings->ipv4_gateway, gateway_text);
  system_ipv4_to_string(settings->ipv4_dns, dns_text);
  config_buffer_append(config_buffer, sizeof(config_buffer), "hostname=");
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       settings->hostname);
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer), "theme=");
  config_buffer_append(config_buffer, sizeof(config_buffer), settings->theme);
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer), "keyboard=");
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       settings->keyboard_layout);
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer), "language=");
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       system_language_or_default(settings->language));
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       "update_channel=");
  config_buffer_append(
      config_buffer, sizeof(config_buffer),
      system_update_channel_or_default(settings->update_channel));
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer), "network_mode=");
  config_buffer_append(
      config_buffer, sizeof(config_buffer),
      system_network_mode_or_default(settings->network_mode));
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       "service_target=");
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       service_target_value);
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer), "splash=");
  config_buffer_append(config_buffer, sizeof(config_buffer), splash_value);
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer), "ipv4=");
  config_buffer_append(config_buffer, sizeof(config_buffer), ipv4_text);
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer), "mask=");
  config_buffer_append(config_buffer, sizeof(config_buffer), mask_text);
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer), "gateway=");
  config_buffer_append(config_buffer, sizeof(config_buffer), gateway_text);
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  config_buffer_append(config_buffer, sizeof(config_buffer), "dns=");
  config_buffer_append(config_buffer, sizeof(config_buffer), dns_text);
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");
  /* Etapa F4 homepage (2026-05-03): persiste a homepage do browser.
   * Se vazia (que so deveria acontecer se um config antigo for
   * carregado e nao tocou no campo), grava o default explicito para
   * que o config.ini pos-save sempre tenha um valor concreto. */
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       "browser_homepage=");
  config_buffer_append(
      config_buffer, sizeof(config_buffer),
      settings->browser_homepage[0] ? settings->browser_homepage
                                    : "https://wikipedia.org");
  config_buffer_append(config_buffer, sizeof(config_buffer), "\nwallpaper=");
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       settings->wallpaper[0] ? settings->wallpaper : "igarape");
  {
    char hex_buf[10];
    static const char hx[] = "0123456789ABCDEF";
    uint32_t acc = settings->accent_color ? (settings->accent_color & 0x00FFFFFFu) : 0x00006B60u;
    hex_buf[0] = '0'; hex_buf[1] = 'x';
    for (int i = 0; i < 6; ++i) {
      hex_buf[2 + i] = hx[(acc >> ((5 - i) * 4)) & 0xFu];
    }
    hex_buf[8] = '\0';
    config_buffer_append(config_buffer, sizeof(config_buffer), "\naccent_color=");
    config_buffer_append(config_buffer, sizeof(config_buffer), hex_buf);
  }
  config_buffer_append(config_buffer, sizeof(config_buffer), "\nreduce_transparency=");
  config_buffer_append(config_buffer, sizeof(config_buffer), settings->reduce_transparency ? "1" : "0");
  config_buffer_append(config_buffer, sizeof(config_buffer), "\nreduce_motion=");
  config_buffer_append(config_buffer, sizeof(config_buffer), settings->reduce_motion ? "1" : "0");
  config_buffer_append(config_buffer, sizeof(config_buffer), "\nmax_performance=");
  config_buffer_append(config_buffer, sizeof(config_buffer), settings->max_performance ? "1" : "0");
  config_buffer_append(config_buffer, sizeof(config_buffer), "\nshell_mode=");
  config_buffer_append(config_buffer, sizeof(config_buffer), settings->shell_mode ? "classic" : "aguas");
  {
    char pct[8];
    uint8_t b = (settings->brightness_pct >= 25u && settings->brightness_pct <= 100u) ? settings->brightness_pct : 100u;
    size_t pi = 0u;
    if (b >= 100u) pct[pi++] = '1';
    if (b >= 10u) pct[pi++] = (char)('0' + (b / 10u) % 10u);
    pct[pi++] = (char)('0' + (b % 10u));
    pct[pi] = '\0';
    config_buffer_append(config_buffer, sizeof(config_buffer), "\nbrightness=");
    config_buffer_append(config_buffer, sizeof(config_buffer), pct);
  }
  {
    char pct[8];
    uint8_t v = settings->volume_pct <= 100u ? settings->volume_pct : 85u;
    size_t pi = 0u;
    if (v >= 100u) pct[pi++] = '1';
    if (v >= 10u) pct[pi++] = (char)('0' + (v / 10u) % 10u);
    pct[pi++] = (char)('0' + (v % 10u));
    pct[pi] = '\0';
    config_buffer_append(config_buffer, sizeof(config_buffer), "\nvolume=");
    config_buffer_append(config_buffer, sizeof(config_buffer), pct);
  }
  config_buffer_append(config_buffer, sizeof(config_buffer), "\ndark_mode=");
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       settings->dark_mode ? "1" : "0");
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       "\ndock_magnification=");
  config_buffer_append(config_buffer, sizeof(config_buffer),
                       settings->dock_magnification ? "1" : "0");
  if (settings->display_width >= 640u && settings->display_height >= 480u) {
    char dbuf[16];
    uint32_t vals[2] = {settings->display_width, settings->display_height};
    const char *keys[2] = {"\ndisplay_width=", "\ndisplay_height="};
    for (int k = 0; k < 2; ++k) {
      uint32_t dv = vals[k];
      size_t di = 0u;
      char rev[8];
      size_t ri = 0u;
      while (dv > 0u && ri < sizeof(rev)) {
        rev[ri++] = (char)('0' + (dv % 10u));
        dv /= 10u;
      }
      while (ri > 0u) dbuf[di++] = rev[--ri];
      dbuf[di] = '\0';
      config_buffer_append(config_buffer, sizeof(config_buffer), keys[k]);
      config_buffer_append(config_buffer, sizeof(config_buffer), dbuf);
    }
  }
  {
    char pbuf[48];
    size_t pi = 0u;
    for (size_t i = 0u;
         i < sizeof(settings->dock_pins) && pi + 4u < sizeof(pbuf); ++i) {
      uint8_t v = settings->dock_pins[i];
      if (v == 0xFFu || v >= 10u) break;
      if (pi > 0u) pbuf[pi++] = ',';
      pbuf[pi++] = (char)('0' + v);
    }
    pbuf[pi] = '\0';
    if (pi > 0u) {
      config_buffer_append(config_buffer, sizeof(config_buffer), "\ndock_pins=");
      config_buffer_append(config_buffer, sizeof(config_buffer), pbuf);
    }
  }
  config_buffer_append(config_buffer, sizeof(config_buffer), "\n");

  return config_write_text_file("/system/config.ini", config_buffer);
}

/* ---- write update repository file ---- */
int config_write_update_repository_file(
    const struct system_settings *settings) {
  char repo_buffer[512];
  char remote_manifest[192];
  const char *channel =
      settings ? system_update_channel_or_default(settings->update_channel)
               : system_update_channel_or_default(NULL);

  if (config_ensure_directory("/system") != 0 ||
      config_ensure_directory("/system/update") != 0 ||
      config_ensure_directory("/system/update/cache") != 0 ||
      config_ensure_directory("/system/update/staged") != 0) {
    return -1;
  }

  system_update_remote_manifest_url(channel, remote_manifest,
                                    sizeof(remote_manifest));
  repo_buffer[0] = '\0';
  config_buffer_append(repo_buffer, sizeof(repo_buffer), "channel=");
  config_buffer_append(repo_buffer, sizeof(repo_buffer), channel);
  config_buffer_append(repo_buffer, sizeof(repo_buffer), "\nbranch=");
  config_buffer_append(repo_buffer, sizeof(repo_buffer),
                       system_update_branch_for_channel(channel));
  config_buffer_append(repo_buffer, sizeof(repo_buffer), "\nsource=");
  config_buffer_append(repo_buffer, sizeof(repo_buffer),
                       "github:henriquefarisco/CapyOS");
  config_buffer_append(repo_buffer, sizeof(repo_buffer), "\nmanifest=");
  config_buffer_append(repo_buffer, sizeof(repo_buffer),
                       system_update_manifest_for_channel(channel));
  config_buffer_append(repo_buffer, sizeof(repo_buffer),
                       "\nremote_manifest=");
  config_buffer_append(repo_buffer, sizeof(repo_buffer), remote_manifest);
  config_buffer_append(repo_buffer, sizeof(repo_buffer), "\n");
  return config_write_text_file("/system/update/repository.ini", repo_buffer);
}

/* ---- apply config line ---- */
static void apply_config_line(struct system_settings *settings,
                              const char *line, size_t len) {
  size_t eq = 0;
  while (eq < len && line[eq] != '=') {
    ++eq;
  }
  if (eq == 0 || eq >= len) {
    return;
  }
  /* Etapa F4 homepage (2026-05-03): bump dos buffers porque
   * `browser_homepage` (16 chars) nao cabe em key[16] (klen <= 15)
   * e a URL pode chegar a 255 chars. Antes era key[16]/value[64]. */
  char key[32];
  char value[SYSTEM_BROWSER_HOMEPAGE_MAX];
  size_t klen = (eq < sizeof(key) - 1) ? eq : (sizeof(key) - 1);
  for (size_t i = 0; i < klen; ++i) {
    key[i] = line[i];
  }
  key[klen] = '\0';
  size_t vlen = len - eq - 1;
  if (vlen >= sizeof(value)) {
    vlen = sizeof(value) - 1;
  }
  for (size_t i = 0; i < vlen; ++i) {
    value[i] = line[eq + 1 + i];
  }
  value[vlen] = '\0';

  if (strings_equal(key, "hostname")) {
    cstring_copy(settings->hostname, sizeof(settings->hostname), value);
  } else if (strings_equal(key, "theme")) {
    cstring_copy(settings->theme, sizeof(settings->theme),
                 strings_equal(value, "CAPYOS") ? "capyos" : value);
  } else if (strings_equal(key, "keyboard")) {
    cstring_copy(settings->keyboard_layout, sizeof(settings->keyboard_layout),
                 value);
  } else if (strings_equal(key, "language")) {
    cstring_copy(settings->language, sizeof(settings->language),
                 system_language_or_default(value));
  } else if (strings_equal(key, "update_channel")) {
    cstring_copy(settings->update_channel, sizeof(settings->update_channel),
                 system_update_channel_or_default(value));
  } else if (strings_equal(key, "network_mode")) {
    cstring_copy(settings->network_mode, sizeof(settings->network_mode),
                 system_network_mode_or_default(value));
  } else if (strings_equal(key, "service_target")) {
    cstring_copy(settings->service_target, sizeof(settings->service_target),
                 system_service_target_or_default(value));
  } else if (strings_equal(key, "splash")) {
    if (value[0] == 'd' || value[0] == 'D') {
      settings->splash_enabled = 0;
    } else {
      settings->splash_enabled = 1;
    }
  } else if (strings_equal(key, "ipv4")) {
    uint32_t parsed = 0;
    if (system_parse_ipv4(value, &parsed) == 0) {
      settings->ipv4_addr = parsed;
    }
  } else if (strings_equal(key, "mask")) {
    uint32_t parsed = 0;
    if (system_parse_ipv4(value, &parsed) == 0) {
      settings->ipv4_mask = parsed;
    }
  } else if (strings_equal(key, "gateway")) {
    uint32_t parsed = 0;
    if (system_parse_ipv4(value, &parsed) == 0) {
      settings->ipv4_gateway = parsed;
    }
  } else if (strings_equal(key, "dns")) {
    uint32_t parsed = 0;
    if (system_parse_ipv4(value, &parsed) == 0) {
      settings->ipv4_dns = parsed;
    }
  } else if (strings_equal(key, "browser_homepage")) {
    if (value[0] != '\0') {
      cstring_copy(settings->browser_homepage,
                   sizeof(settings->browser_homepage), value);
    }
  } else if (strings_equal(key, "wallpaper")) {
    cstring_copy(settings->wallpaper, sizeof(settings->wallpaper), value);
  } else if (strings_equal(key, "accent_color")) {
    uint32_t acc = 0u;
    const char *hp = (value[0] == '0' && (value[1] == 'x' || value[1] == 'X')) ? value + 2 : value;
    int valid_hex = 0;
    while (*hp) {
      char c = *hp++;
      uint32_t d = 0u;
      if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
      else if (c >= 'a' && c <= 'f') d = 10u + (uint32_t)(c - 'a');
      else if (c >= 'A' && c <= 'F') d = 10u + (uint32_t)(c - 'A');
      else { valid_hex = 0; break; }
      acc = (acc << 4) | d;
      valid_hex = 1;
    }
    if (valid_hex) settings->accent_color = acc & 0x00FFFFFFu;
  } else if (strings_equal(key, "reduce_transparency")) {
    settings->reduce_transparency = (value[0] == '1') ? 1u : 0u;
  } else if (strings_equal(key, "reduce_motion")) {
    settings->reduce_motion = (value[0] == '1') ? 1u : 0u;
  } else if (strings_equal(key, "max_performance")) {
    settings->max_performance = (value[0] == '1') ? 1u : 0u;
  } else if (strings_equal(key, "shell_mode")) {
    settings->shell_mode = strings_equal(value, "classic") ? 1u : 0u;
  } else if (strings_equal(key, "brightness")) {
    uint32_t val = 0u;
    for (size_t k = 0; value[k] >= '0' && value[k] <= '9'; ++k) {
      val = val * 10u + (uint32_t)(value[k] - '0');
    }
    if (val >= 25u && val <= 100u) settings->brightness_pct = (uint8_t)val;
  } else if (strings_equal(key, "volume")) {
    uint32_t val = 0u;
    for (size_t k = 0; value[k] >= '0' && value[k] <= '9'; ++k) {
      val = val * 10u + (uint32_t)(value[k] - '0');
    }
    if (val <= 100u) settings->volume_pct = (uint8_t)val;
  } else if (strings_equal(key, "dark_mode")) {
    settings->dark_mode = (value[0] == '1') ? 1u : 0u;
  } else if (strings_equal(key, "dock_magnification")) {
    settings->dock_magnification = (value[0] == '0') ? 0u : 1u;
  } else if (strings_equal(key, "display_width")) {
    uint32_t val = 0u;
    for (size_t k = 0; value[k] >= '0' && value[k] <= '9'; ++k) {
      val = val * 10u + (uint32_t)(value[k] - '0');
    }
    if (val >= 640u && val <= 4096u) settings->display_width = (uint16_t)val;
  } else if (strings_equal(key, "display_height")) {
    uint32_t val = 0u;
    for (size_t k = 0; value[k] >= '0' && value[k] <= '9'; ++k) {
      val = val * 10u + (uint32_t)(value[k] - '0');
    }
    if (val >= 480u && val <= 4096u) settings->display_height = (uint16_t)val;
  } else if (strings_equal(key, "dock_pins")) {
    size_t out_i = 0u;
    uint32_t cur = 0u;
    int in_num = 0;
    for (size_t i = 0; i < sizeof(settings->dock_pins); ++i)
      settings->dock_pins[i] = 0xFFu;
    for (size_t k = 0;; ++k) {
      char c = value[k];
      if (c >= '0' && c <= '9') {
        cur = cur * 10u + (uint32_t)(c - '0');
        in_num = 1;
      } else {
        if (in_num && cur < 10u &&
            out_i < sizeof(settings->dock_pins)) {
          settings->dock_pins[out_i++] = (uint8_t)cur;
        }
        cur = 0u;
        in_num = 0;
        if (c == '\0') break;
      }
    }
  }
}

/* ---- load settings ---- */
int system_load_settings(struct system_settings *out) {
  if (!out) {
    return -1;
  }
  system_settings_set_defaults(out);

  struct file *f = vfs_open("/system/config.ini", 0);
  if (!f) {
    return -1;
  }
  size_t size = 0;
  if (f->dentry && f->dentry->inode) {
    size = f->dentry->inode->size;
  }
  char *buffer = (char *)kalloc(size + 1);
  if (!buffer) {
    vfs_close(f);
    return -1;
  }
  long read = vfs_read(f, buffer, size);
  vfs_close(f);
  if (read < 0) {
    kfree(buffer);
    return -1;
  }
  buffer[read] = '\0';

  size_t start = 0;
  for (size_t i = 0; i <= (size_t)read; ++i) {
    if (i == (size_t)read || buffer[i] == '\n') {
      size_t len = i - start;
      if (len > 0) {
        apply_config_line(out, &buffer[start], len);
      }
      start = i + 1;
    }
  }
  kfree(buffer);
  return 0;
}

/* ---- save settings ---- */
int system_save_settings(const struct system_settings *settings) {
  struct session_context *previous_session = NULL;
  const struct user_record *previous_user = NULL;
  int rc = 0;
  if (!settings) {
    return -1;
  }

  previous_session = session_active();
  previous_user = previous_session ? session_user(previous_session) : NULL;
  if (previous_user && previous_user->username[0]) {
    struct vfs_metadata meta;
    meta.uid = previous_user->uid;
    meta.gid = previous_user->gid;
    meta.perm = 0644;
    (void)vfs_set_metadata("/system/config.ini", &meta);
  }
  session_set_active(NULL);

  if (config_write_settings_file(settings) != 0) {
    rc = -1;
    goto done;
  }
  config_sync_root_device();
  if (config_verify_config_file(
          settings->hostname, settings->theme, settings->keyboard_layout,
          settings->language, settings->update_channel, settings->network_mode,
          settings->service_target, settings->splash_enabled,
          settings->ipv4_addr, settings->ipv4_mask, settings->ipv4_gateway,
          settings->ipv4_dns) != 0) {
    rc = -1;
    goto done;
  }
  if (config_write_update_repository_file(settings) != 0) {
    rc = -1;
    goto done;
  }

done:
  session_set_active(previous_session);
  return rc;
}

/* ---- convenience save functions ---- */
int system_save_keyboard_layout(const char *layout) {
  if (!layout) {
    return -1;
  }
  struct system_settings settings;
  system_settings_set_defaults(&settings);
  system_load_settings(&settings);
  cstring_copy(settings.keyboard_layout, sizeof(settings.keyboard_layout),
               layout);
  return system_save_settings(&settings);
}

int system_save_theme(const char *theme) {
  struct system_settings settings;
  const char *validated = validate_theme(theme);
  system_settings_set_defaults(&settings);
  system_load_settings(&settings);
  cstring_copy(settings.theme, sizeof(settings.theme), validated);
  return system_save_settings(&settings);
}

int system_save_splash_enabled(int enabled) {
  struct system_settings settings;
  system_settings_set_defaults(&settings);
  system_load_settings(&settings);
  settings.splash_enabled = enabled ? 1 : 0;
  return system_save_settings(&settings);
}

int system_save_network_ipv4(uint32_t addr, uint32_t mask, uint32_t gateway,
                             uint32_t dns) {
  struct system_settings settings;
  system_settings_set_defaults(&settings);
  system_load_settings(&settings);
  cstring_copy(settings.network_mode, sizeof(settings.network_mode), "static");
  settings.ipv4_addr = addr;
  settings.ipv4_mask = mask;
  settings.ipv4_gateway = gateway;
  settings.ipv4_dns = dns;
  return system_save_settings(&settings);
}

int system_save_network_mode(const char *mode) {
  struct system_settings settings;
  system_settings_set_defaults(&settings);
  system_load_settings(&settings);
  cstring_copy(settings.network_mode, sizeof(settings.network_mode),
               system_network_mode_or_default(mode));
  return system_save_settings(&settings);
}

int system_save_service_target(const char *target) {
  struct system_settings settings;
  system_settings_set_defaults(&settings);
  system_load_settings(&settings);
  cstring_copy(settings.service_target, sizeof(settings.service_target),
               system_service_target_or_default(target));
  return system_save_settings(&settings);
}

int system_save_update_channel(const char *channel) {
  struct system_settings settings;
  system_settings_set_defaults(&settings);
  system_load_settings(&settings);
  cstring_copy(settings.update_channel, sizeof(settings.update_channel),
               system_update_channel_or_default(channel));
  return system_save_settings(&settings);
}
