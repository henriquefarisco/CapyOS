#include "internal/network_internal.h"

#include "auth/privilege.h"
#include "net/wifi.h"

static void wifi_print_u64(uint64_t val) {
  char buf[21];
  size_t pos = 0u;
  if (val == 0u) {
    shell_print("0");
    return;
  }
  while (val > 0u && pos < sizeof(buf) - 1u) {
    buf[pos++] = (char)('0' + (val % 10u));
    val /= 10u;
  }
  for (size_t i = pos; i > 0u; --i) {
    char ch[2] = {buf[i - 1u], '\0'};
    shell_print(ch);
  }
}

static void wifi_print_mac(const uint8_t mac[6]) {
  static const char hex[] = "0123456789ABCDEF";
  char out[18];
  for (size_t i = 0u; i < 6u; ++i) {
    out[i * 3u + 0u] = hex[(mac[i] >> 4) & 0xFu];
    out[i * 3u + 1u] = hex[mac[i] & 0xFu];
    out[i * 3u + 2u] = (i + 1u < 6u) ? ':' : '\0';
  }
  shell_print(out);
}

static void wifi_print_hex16(uint16_t v) {
  static const char hex[] = "0123456789ABCDEF";
  char out[7] = {'0', 'x', hex[(v >> 12) & 0xFu], hex[(v >> 8) & 0xFu],
                 hex[(v >> 4) & 0xFu], hex[v & 0xFu], '\0'};
  shell_print(out);
}

int net_cmd_wifi_status(struct shell_context *ctx, int argc, char **argv) {
  const char *lang = shell_current_language();
  struct wifi_status st;
  (void)ctx;
  if (shell_handle_help(
          argc, argv, "wifi-status",
          localization_select(lang,
                              "Exibe estado do adaptador e link WiFi 802.11.",
                              "Shows 802.11 WiFi adapter and link state.",
                              "Muestra el estado del adaptador y enlace WiFi 802.11."))) {
    return 0;
  }
  if (wifi_get_status(&st) != 0 || !st.available) {
    shell_print("WiFi adapter: unavailable");
    if (st.unavailable_reason[0]) {
      shell_print(" (");
      shell_print(st.unavailable_reason);
      if (st.pci_vendor != 0u) {
        shell_print(" ");
        wifi_print_hex16(st.pci_vendor);
        shell_print(":");
        wifi_print_hex16(st.pci_device);
      }
      shell_print(")");
    }
    shell_newline();
    return 0;
  }
  shell_print("WiFi driver: ");
  shell_print(st.driver_name);
  shell_print(" (");
  wifi_print_hex16(st.pci_vendor);
  shell_print(":");
  wifi_print_hex16(st.pci_device);
  shell_print(") MAC=");
  wifi_print_mac(st.mac);
  shell_newline();
  shell_print("State: ");
  shell_print(wifi_state_name(st.state));
  if (st.state == WIFI_STATE_CONNECTED) {
    shell_print(" SSID=");
    shell_print(st.ssid);
    shell_print(" BSSID=");
    wifi_print_mac(st.bssid);
    shell_print(" SEC=");
    shell_print(wifi_security_name(st.security));
    shell_print(" CH=");
    wifi_print_u64(st.channel);
  }
  shell_newline();
  shell_print("Frames TX=");
  wifi_print_u64(st.tx_frames);
  shell_print(" RX=");
  wifi_print_u64(st.rx_frames);
  shell_print(" CCMP(tx=");
  wifi_print_u64(st.tx_encrypted);
  shell_print(", rx=");
  wifi_print_u64(st.rx_decrypted);
  shell_print(", replay=");
  wifi_print_u64(st.rx_replay_drops);
  shell_print(", mic_err=");
  wifi_print_u64(st.rx_mic_errors);
  shell_print(")\n");
  return 0;
}

int net_cmd_wifi_scan(struct shell_context *ctx, int argc, char **argv) {
  const char *lang = shell_current_language();
  struct wifi_bss_info list[WIFI_MAX_SCAN_RESULTS];
  size_t count = 0u;
  (void)ctx;
  if (shell_handle_help(
          argc, argv, "wifi-scan",
          localization_select(lang, "Varre redes WiFi 802.11 disponiveis.",
                              "Scans for available 802.11 WiFi networks.",
                              "Escanea redes WiFi 802.11 disponibles."))) {
    return 0;
  }
  if (!wifi_driver_available()) {
    shell_print_error(localization_select(lang,
                                          "Adaptador WiFi indisponivel.\n",
                                          "WiFi adapter unavailable.\n",
                                          "Adaptador WiFi no disponible.\n"));
    return -1;
  }
  if (wifi_scan(list, WIFI_MAX_SCAN_RESULTS, &count) != 0) {
    shell_print_error("WiFi scan failed.\n");
    return -1;
  }
  shell_print("Found ");
  wifi_print_u64((uint64_t)count);
  shell_print(" BSS(s):\n");
  for (size_t i = 0u; i < count; ++i) {
    shell_print("  ");
    shell_print(list[i].ssid);
    shell_print(" [");
    wifi_print_mac(list[i].bssid);
    shell_print("] ch=");
    wifi_print_u64(list[i].channel);
    shell_print(" sec=");
    shell_print(wifi_security_name(list[i].security));
    shell_newline();
  }
  return 0;
}

int net_cmd_wifi_connect(struct shell_context *ctx, int argc, char **argv) {
  const char *lang = shell_current_language();
  if (shell_handle_help(
          argc, argv, "wifi-connect <ssid> [passphrase]",
          localization_select(
              lang,
              "Conecta a uma rede WiFi aberta, WPA2-PSK ou WPA3-SAE.",
              "Connects to an Open, WPA2-PSK or WPA3-SAE WiFi network.",
              "Conecta a una red WiFi abierta, WPA2-PSK o WPA3-SAE."))) {
    return 0;
  }
  if (!privilege_session_is_admin(ctx ? ctx->session : NULL)) {
    privilege_log_denied(
        "wifi-connect",
        (ctx && ctx->session) ? session_user(ctx->session) : NULL);
    shell_print_error(localization_select(
        lang, "Permissao negada: requer sessao administrativa.\n",
        "Permission denied: administrator session required.\n",
        "Permiso denegado: requiere sesion administrativa.\n"));
    return -1;
  }
  if (argc < 2) {
    shell_print_error("Usage: wifi-connect <ssid> [passphrase]\n");
    return -1;
  }
  if (!wifi_driver_available()) {
    shell_print_error("WiFi adapter unavailable.\n");
    return -1;
  }
  const char *pass = argc >= 3 ? argv[2] : NULL;
  if (wifi_connect(argv[1], pass) != 0) {
    shell_print_error("WiFi connection failed.\n");
    return -1;
  }
  shell_print_ok("WiFi connected.\n");
  return 0;
}

int net_cmd_wifi_disconnect(struct shell_context *ctx, int argc, char **argv) {
  const char *lang = shell_current_language();
  if (shell_handle_help(
          argc, argv, "wifi-disconnect",
          localization_select(lang, "Desconecta da rede WiFi atual.",
                              "Disconnects from the current WiFi network.",
                              "Desconecta de la red WiFi actual."))) {
    return 0;
  }
  if (!privilege_session_is_admin(ctx ? ctx->session : NULL)) {
    privilege_log_denied(
        "wifi-disconnect",
        (ctx && ctx->session) ? session_user(ctx->session) : NULL);
    shell_print_error("Permission denied: administrator session required.\n");
    return -1;
  }
  (void)wifi_disconnect();
  shell_print_ok("WiFi disconnected.\n");
  return 0;
}
