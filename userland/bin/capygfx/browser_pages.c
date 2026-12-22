/*
 * userland/bin/capygfx/browser_pages.c — Internal capy:// pages for
 * Navegador Capy. Pure freestanding C (no libc).
 */
#include "browser_pages.h"

static char g_search_label[64] = BROWSER_PAGES_DEFAULT_SEARCH_LABEL;
static char g_search_action[256] = BROWSER_PAGES_DEFAULT_SEARCH_ACTION;

static char bp_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int bp_eq_ci(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (bp_lower(a[i]) != bp_lower(b[i])) return 0;
    i++;
  }
  return a[i] == '\0' && b[i] == '\0';
}

static int bp_prefix_ci(const char *s, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    if (!s[i] || bp_lower(s[i]) != bp_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

static size_t bp_puts(char *buf, size_t cap, size_t pos, const char *s) {
  if (!buf || !s || cap == 0u) return pos;
  while (*s && pos + 1u < cap) buf[pos++] = *s++;
  buf[pos] = '\0';
  return pos;
}

static size_t bp_puts_html(char *buf, size_t cap, size_t pos, const char *s) {
  if (!buf || !s || cap == 0u) return pos;
  while (*s && pos + 6u < cap) {
    char c = *s++;
    if (c == '<') pos = bp_puts(buf, cap, pos, "&lt;");
    else if (c == '>') pos = bp_puts(buf, cap, pos, "&gt;");
    else if (c == '&') pos = bp_puts(buf, cap, pos, "&amp;");
    else if (c == '"') pos = bp_puts(buf, cap, pos, "&quot;");
    else {
      buf[pos++] = c;
      buf[pos] = '\0';
    }
  }
  return pos;
}

static size_t bp_putu(char *buf, size_t cap, size_t pos, uint64_t v) {
  char tmp[24];
  int n = 0;
  if (v == 0u) tmp[n++] = '0';
  else {
    while (v > 0u && n < (int)sizeof(tmp)) {
      tmp[n++] = (char)('0' + (v % 10u));
      v /= 10u;
    }
  }
  while (n > 0 && pos + 1u < cap) buf[pos++] = tmp[--n];
  if (pos < cap) buf[pos] = '\0';
  return pos;
}

static size_t bp_head(char *buf, size_t cap, const char *title) {
  size_t p = 0u;
  p = bp_puts(buf, cap, p, "<!doctype html><html><head><meta charset=\"utf-8\"><title>");
  p = bp_puts_html(buf, cap, p, title);
  p = bp_puts(buf, cap, p,
              "</title><style>"
              "body{margin:0;padding:24px;font-family:sans-serif;"
              "background:linear-gradient(135deg,#e8f4f8,#f7fafc,#fef7ec);"
              "color:#0f172a;}"
              ".wrap{max-width:960px;margin:0 auto;}"
              ".hero{display:flex;align-items:center;justify-content:space-between;"
              "background:rgba(255,255,255,0.92);border:1px solid #cbd5e1;"
              "border-radius:16px;padding:18px 22px;"
              "box-shadow:0 6px 18px rgba(15,23,42,0.07);margin-bottom:16px;}"
              ".brand{display:flex;align-items:center;gap:12px;}"
              "h1{color:#0f766e;font-size:24px;margin:0 0 2px 0;}"
              "h2{color:#0f172a;font-size:16px;margin:12px 0 8px 0;}"
              "a{color:#0b6bcb;text-decoration:none;}"
              ".search{display:flex;gap:8px;margin:14px 0;}"
              ".search input{flex:1;background:#ffffff;border:1px solid #cbd5e1;"
              "border-radius:18px;padding:8px 16px;}"
              ".search button{background:#0f766e;color:#ffffff;"
              "border-radius:18px;padding:8px 18px;font-weight:bold;}"
              ".grid{display:grid;grid-template-columns:1fr 1fr 1fr;gap:12px;}"
              ".card{background:rgba(255,255,255,0.92);border:1px solid #e2e8f0;"
              "border-radius:14px;padding:14px 16px;"
              "box-shadow:0 3px 10px rgba(15,23,42,0.05);}"
              ".card b{color:#0f172a;font-size:14px;}"
              ".sub{color:#64748b;font-size:12px;margin:4px 0 0 0;}"
              ".pill{display:inline-block;background:#e0f2fe;color:#0369a1;"
              "border-radius:12px;padding:4px 10px;font-size:12px;}"
              ".ok{color:#15803d;}.warn{color:#b45309;}"
              "</style></head><body>");
  return p;
}

static size_t bp_render_start(char *buf, size_t cap,
                              const struct browser_history_store *history,
                              const struct http_privacy_stats *priv,
                              int private_mode) {
  size_t p = bp_head(buf, cap, "Navegador Capy");
  size_t bm_shown = 0u;
  p = bp_puts(buf, cap, p,
              "<div class=\"wrap\"><div class=\"hero\"><div class=\"brand\">"
              "<svg width=\"40\" height=\"40\" viewBox=\"0 0 40 40\">"
              "<rect x=\"2\" y=\"2\" width=\"36\" height=\"36\" rx=\"10\" fill=\"#0f766e\"/>"
              "<circle cx=\"20\" cy=\"18\" r=\"9\" fill=\"#5eead4\"/>"
              "<path d=\"M12 28 Q20 22 28 28\" stroke=\"#ffffff\" stroke-width=\"3\" fill=\"none\"/>"
              "</svg><div><h1>Navegador Capy</h1>"
              "<p class=\"sub\">");
  if (private_mode) {
    p = bp_puts(buf, cap, p,
                "Modo Privado ativo — histórico e cookies persistentes suspensos.");
  } else {
    p = bp_puts(buf, cap, p,
                "Motor nativo CapyOS · HTTPS/TLS 1.2 · CapyJS 2.0 · Proteção ativa");
  }
  p = bp_puts(buf, cap, p,
              "</p></div></div><span class=\"pill\">0.8.0-alpha</span></div>"
              "<form class=\"search\" action=\"");
  p = bp_puts_html(buf, cap, p, g_search_action);
  p = bp_puts(buf, cap, p,
              "\" method=\"get\">"
              "<input type=\"search\" name=\"q\" "
              "placeholder=\"Pesquisar na web ou digitar endereço...\">"
              "<button type=\"submit\">Pesquisar</button></form>"
              "<h2>Acesso Rápido</h2><div class=\"grid\">");
  if (history && history->bookmark_count > 0u) {
    size_t i;
    for (i = 0u; i < history->bookmark_count && bm_shown < 2u; ++i) {
      p = bp_puts(buf, cap, p, "<a class=\"card\" href=\"");
      p = bp_puts_html(buf, cap, p, history->bookmarks[i].url);
      p = bp_puts(buf, cap, p, "\"><b>");
      p = bp_puts_html(buf, cap, p,
                       history->bookmarks[i].title[0]
                           ? history->bookmarks[i].title
                           : history->bookmarks[i].url);
      p = bp_puts(buf, cap, p, "</b><p class=\"sub\">Favorito salvo</p></a>");
      bm_shown++;
    }
  }
  if (bm_shown == 0u) {
    p = bp_puts(buf, cap, p, "<a class=\"card\" href=\"");
    p = bp_puts_html(buf, cap, p, g_search_action);
    p = bp_puts(buf, cap, p, "\"><b>");
    p = bp_puts_html(buf, cap, p, g_search_label);
    p = bp_puts(buf, cap, p, "</b><p class=\"sub\">Buscador configurável</p></a>");
  }
  p = bp_puts(buf, cap, p,
              "<a class=\"card\" href=\"capy://bookmarks\">"
              "<b>Favoritos</b><p class=\"sub\">Sites salvos</p></a>"
              "<a class=\"card\" href=\"capy://games\">"
              "<b>Jogos HTML5</b><p class=\"sub\">Canvas 2D e JS nativo</p></a>"
              "<a class=\"card\" href=\"capy://history\">"
              "<b>Histórico</b><p class=\"sub\">Páginas visitadas</p></a>"
              "<a class=\"card\" href=\"capy://downloads\">"
              "<b>Downloads</b><p class=\"sub\">/home/admin/Downloads</p></a>"
              "<a class=\"card\" href=\"capy://security\">"
              "<b>Escudo de Segurança</b><p class=\"sub\">Anti-rastreio e CSP</p></a>"
              "</div>");
  if (priv) {
    p = bp_puts(buf, cap, p, "<div class=\"card\" style=\"margin-top:14px;\"><p class=\"ok\" style=\"margin:0;\">Proteção ativa: ");
    p = bp_putu(buf, cap, p, priv->trackers_blocked);
    p = bp_puts(buf, cap, p, " rastreadores bloqueados · ");
    p = bp_putu(buf, cap, p, priv->params_stripped);
    p = bp_puts(buf, cap, p, " parâmetros removidos · ");
    p = bp_putu(buf, cap, p, priv->ssrf_blocked + priv->csp_blocked);
    p = bp_puts(buf, cap, p, " ameaças mitigadas.</p></div>");
  }
  p = bp_puts(buf, cap, p, "</div>");
  p = bp_puts(buf, cap, p, "</body></html>");
  return p;
}

static size_t bp_render_history(char *buf, size_t cap,
                                const struct browser_history_store *hist) {
  size_t p = bp_head(buf, cap, "Historico - CapyBrowser");
  size_t i;
  p = bp_puts(buf, cap, p,
              "<h1>Historico de Navegacao</h1>"
              "<p><a href=\"capy://start\">Voltar ao Inicio</a> | "
              "<a href=\"capy://history-clear\">Limpar Historico</a></p><hr>");
  if (!hist || hist->count == 0u) {
    p = bp_puts(buf, cap, p, "<p>Nenhum site registrado no historico.</p>");
  } else {
    p = bp_puts(buf, cap, p, "<p>Total salvo em disco (CAPYFS): ");
    p = bp_putu(buf, cap, p, hist->count);
    p = bp_puts(buf, cap, p, " paginas.</p>");
    for (i = hist->count; i > 0u; --i) {
      const struct browser_history_entry *e = &hist->entries[i - 1u];
      p = bp_puts(buf, cap, p, "<p><a href=\"");
      p = bp_puts_html(buf, cap, p, e->url);
      p = bp_puts(buf, cap, p, "\">");
      p = bp_puts_html(buf, cap, p, e->title[0] ? e->title : e->url);
      p = bp_puts(buf, cap, p, "</a> - ");
      p = bp_puts_html(buf, cap, p, e->url);
      p = bp_puts(buf, cap, p, "</p>");
    }
  }
  p = bp_puts(buf, cap, p, "</body></html>");
  return p;
}

static size_t bp_render_bookmarks(char *buf, size_t cap,
                                  const struct browser_history_store *hist) {
  size_t p = bp_head(buf, cap, "Favoritos - CapyBrowser");
  size_t i;
  p = bp_puts(buf, cap, p,
              "<h1>Favoritos</h1>"
              "<p><a href=\"capy://start\">Voltar ao Inicio</a></p><hr>");
  if (!hist || hist->bookmark_count == 0u) {
    p = bp_puts(buf, cap, p,
                "<p>Nenhum favorito salvo. Clique na estrela na barra acima "
                "para salvar um site.</p>");
  } else {
    for (i = 0u; i < hist->bookmark_count; ++i) {
      p = bp_puts(buf, cap, p, "<p><a href=\"");
      p = bp_puts_html(buf, cap, p, hist->bookmarks[i].url);
      p = bp_puts(buf, cap, p, "\">");
      p = bp_puts_html(buf, cap, p, hist->bookmarks[i].title);
      p = bp_puts(buf, cap, p, "</a></p>");
    }
  }
  p = bp_puts(buf, cap, p, "</body></html>");
  return p;
}

static size_t bp_render_downloads(char *buf, size_t cap,
                                  const struct browser_download_manager *dl) {
  size_t p = bp_head(buf, cap, "Downloads - CapyBrowser");
  size_t i;
  p = bp_puts(buf, cap, p,
              "<h1>Downloads</h1>"
              "<p><a href=\"capy://start\">Voltar ao Inicio</a></p><hr>");
  if (!dl || dl->count == 0u) {
    p = bp_puts(buf, cap, p,
                "<p>Nenhum download realizado nesta sessao. Arquivos salvos em "
                "/home/admin/Downloads/.</p>");
  } else {
    for (i = dl->count; i > 0u; --i) {
      const struct browser_download_item *it = &dl->items[i - 1u];
      const char *st = "Concluido";
      if (it->status == BROWSER_DL_IN_PROGRESS) st = "Baixando";
      else if (it->status == BROWSER_DL_FAILED) st = "Falhou";
      else if (it->status == BROWSER_DL_BLOCKED) st = "Bloqueado";
      p = bp_puts(buf, cap, p, "<p><b>");
      p = bp_puts_html(buf, cap, p, it->filename);
      p = bp_puts(buf, cap, p, "</b> [");
      p = bp_puts(buf, cap, p, st);
      p = bp_puts(buf, cap, p, "] - ");
      p = bp_putu(buf, cap, p, it->bytes_received);
      p = bp_puts(buf, cap, p, " bytes - ");
      p = bp_puts_html(buf, cap, p, it->save_path);
      p = bp_puts(buf, cap, p, "</p>");
    }
  }
  p = bp_puts(buf, cap, p, "</body></html>");
  return p;
}

static size_t bp_render_security(char *buf, size_t cap,
                                 const struct http_privacy_stats *priv,
                                 int private_mode) {
  size_t p = bp_head(buf, cap, "Seguranca e Anti-Rastreamento");
  p = bp_puts(buf, cap, p,
              "<h1>Escudo Anti-Rastreamento e Anti-Hacking</h1>"
              "<p><a href=\"capy://start\">Voltar ao Inicio</a> | "
              "<a href=\"capy://toggle-private\">");
  p = bp_puts(buf, cap, p,
              private_mode ? "Desativar Modo Privado" : "Ativar Modo Privado");
  p = bp_puts(buf, cap, p, "</a></p><hr>");
  p = bp_puts(buf, cap, p,
              "<h2>Defesas Ativas</h2>"
              "<p class=\"ok\">[ATIVO] TLS 1.2 estrito (BearSSL + 148 raizes CA) e HSTS</p>"
              "<p class=\"ok\">[ATIVO] HTTPS-First e bloqueio de conteudo misto</p>"
              "<p class=\"ok\">[ATIVO] Bloqueio de rastreadores, anuncios e telemetria</p>"
              "<p class=\"ok\">[ATIVO] Remocao de parametros de rastreio (utm_*, fbclid, gclid, si)</p>"
              "<p class=\"ok\">[ATIVO] Isolamento de cookies First-Party + DNT/Sec-GPC</p>"
              "<p class=\"ok\">[ATIVO] Referrer-Policy strict-origin-when-cross-origin</p>"
              "<p class=\"ok\">[ATIVO] Protecao SSRF / rede privada (RFC1918/loopback/metadata)</p>"
              "<p class=\"ok\">[ATIVO] Content-Security-Policy (CSP) e bloqueio de javascript:/file:</p>"
              "<p class=\"ok\">[ATIVO] Sandbox CapyJS (limite de passos, pilha, memoria e anti-fingerprinting)</p>");
  if (priv) {
    p = bp_puts(buf, cap, p, "<hr><h2>Estatisticas desta Sessao</h2><p>Rastreadores bloqueados: ");
    p = bp_putu(buf, cap, p, priv->trackers_blocked);
    p = bp_puts(buf, cap, p, "</p><p>Parametros de rastreamento removidos: ");
    p = bp_putu(buf, cap, p, priv->params_stripped);
    p = bp_puts(buf, cap, p, "</p><p>Cookies de terceiros bloqueados: ");
    p = bp_putu(buf, cap, p, priv->third_party_cookies_blocked);
    p = bp_puts(buf, cap, p, "</p><p>Tentativas de SSRF/rede privada bloqueadas: ");
    p = bp_putu(buf, cap, p, priv->ssrf_blocked);
    p = bp_puts(buf, cap, p, "</p><p>Violacoes de CSP bloqueadas: ");
    p = bp_putu(buf, cap, p, priv->csp_blocked);
    p = bp_puts(buf, cap, p, "</p><p>Esquemas perigosos bloqueados: ");
    p = bp_putu(buf, cap, p, priv->dangerous_scheme_blocked);
    p = bp_puts(buf, cap, p, "</p>");
  }
  p = bp_puts(buf, cap, p, "</body></html>");
  return p;
}

static size_t bp_render_games(char *buf, size_t cap) {
  size_t p = bp_head(buf, cap, "Jogos HTML5 - CapyBrowser");
  p = bp_puts(buf, cap, p,
              "<h1>Jogos HTML5 / Canvas + CapyJS</h1>"
              "<p><a href=\"capy://start\">Voltar ao Inicio</a> | "
              "<a href=\"https://play2048.co/\">2048 Online</a> | "
              "<a href=\"https://js13kgames.com/\">JS13k Games</a></p>"
              "<p id=\"score\">CapyArcade (Setas ou WASD para mover, R para reiniciar) | Pontos: 0</p>"
              "<canvas id=\"game\" width=\"400\" height=\"240\"></canvas>"
              "<script>"
              "const c = document.getElementById('game');"
              "const ctx = c.getContext('2d');"
              "const scoreEl = document.getElementById('score');"
              "let px = 10; let py = 6; let dx = 1; let dy = 0;"
              "let fx = 14; let fy = 6; let score = 0; let tick = 0;"
              "let body = [{x:10,y:6},{x:9,y:6},{x:8,y:6}];"
              "document.addEventListener('keydown', (e) => {"
              "  if ((e.key === 'ArrowUp' || e.key === 'w') && dy === 0) { dx = 0; dy = -1; }"
              "  if ((e.key === 'ArrowDown' || e.key === 's') && dy === 0) { dx = 0; dy = 1; }"
              "  if ((e.key === 'ArrowLeft' || e.key === 'a') && dx === 0) { dx = -1; dy = 0; }"
              "  if ((e.key === 'ArrowRight' || e.key === 'd') && dx === 0) { dx = 1; dy = 0; }"
              "  if (e.key === 'r') { px=10; py=6; dx=1; dy=0; score=0; body=[{x:10,y:6},{x:9,y:6}]; }"
              "});"
              "function draw() {"
              "  ctx.fillStyle = '#0f172a'; ctx.fillRect(0, 0, 400, 240);"
              "  ctx.fillStyle = '#ef4444'; ctx.fillRect(fx * 16 + 2, fy * 16 + 2, 12, 12);"
              "  for (let i = 0; i < body.length; i++) {"
              "    ctx.fillStyle = i === 0 ? '#22c55e' : '#16a34a';"
              "    ctx.fillRect(body[i].x * 16 + 1, body[i].y * 16 + 1, 14, 14);"
              "  }"
              "  ctx.fillStyle = '#e2e8f0'; ctx.fillText('CAPY SNAKE', 8, 8);"
              "}"
              "function step() {"
              "  tick++;"
              "  if (tick % 3 === 0) {"
              "    px = (px + dx + 25) % 25; py = (py + dy + 15) % 15;"
              "    body.push({x: px, y: py});"
              "    if (px === fx && py === fy) {"
              "      score += 10;"
              "      fx = Math.floor(Math.random() * 23) + 1;"
              "      fy = Math.floor(Math.random() * 13) + 1;"
              "      scoreEl.textContent = 'CapyArcade (Setas/WASD) | Pontos: ' + score;"
              "    } else { body.shift(); }"
              "  }"
              "  draw();"
              "  window.requestAnimationFrame(step);"
              "}"
              "draw(); window.requestAnimationFrame(step);"
              "</script></body></html>");
  return p;
}

void browser_pages_set_search_engine(const char *label, const char *action_url) {
  if (!label || !label[0]) {
    (void)bp_puts(g_search_label, sizeof(g_search_label), 0u,
                  BROWSER_PAGES_DEFAULT_SEARCH_LABEL);
  } else {
    (void)bp_puts(g_search_label, sizeof(g_search_label), 0u, label);
  }
  if (!action_url || !action_url[0] ||
      (!bp_prefix_ci(action_url, "https://") &&
       !bp_prefix_ci(action_url, "http://"))) {
    (void)bp_puts(g_search_action, sizeof(g_search_action), 0u,
                  BROWSER_PAGES_DEFAULT_SEARCH_ACTION);
  } else {
    (void)bp_puts(g_search_action, sizeof(g_search_action), 0u, action_url);
  }
}

const char *browser_pages_get_search_label(void) { return g_search_label; }

const char *browser_pages_get_search_action(void) { return g_search_action; }

int browser_pages_is_internal(const char *url) {
  if (!url) return 0;
  return bp_eq_ci(url, "http://start.capyos/") ||
         bp_eq_ci(url, "https://start.capyos/") ||
         bp_prefix_ci(url, "capy://");
}

size_t browser_pages_render(const char *url,
                            const struct browser_history_store *history,
                            const struct browser_download_manager *downloads,
                            const struct http_privacy_stats *privacy,
                            int private_mode,
                            char *out_html, size_t out_cap) {
  if (!url || !out_html || out_cap < 128u) return 0u;
  if (bp_eq_ci(url, "http://start.capyos/") ||
      bp_eq_ci(url, "https://start.capyos/") ||
      bp_eq_ci(url, "capy://start")) {
    return bp_render_start(out_html, out_cap, history, privacy, private_mode);
  }
  if (bp_eq_ci(url, "capy://history") || bp_eq_ci(url, "capy://history-clear"))
    return bp_render_history(out_html, out_cap, history);
  if (bp_eq_ci(url, "capy://bookmarks"))
    return bp_render_bookmarks(out_html, out_cap, history);
  if (bp_eq_ci(url, "capy://downloads"))
    return bp_render_downloads(out_html, out_cap, downloads);
  if (bp_eq_ci(url, "capy://security") || bp_eq_ci(url, "capy://toggle-private"))
    return bp_render_security(out_html, out_cap, privacy, private_mode);
  if (bp_eq_ci(url, "capy://games"))
    return bp_render_games(out_html, out_cap);
  return 0u;
}
