/*
 * userland/bin/capygfx/browser_youtube_render.c — Dark-mode (#0F0F0F) 2-column
 * Flexbox HTML synthesizer for YouTube watch and search/feed pages.
 */
#include "browser_youtube.h"
#include "browser_youtube_internal.h"

static void yb_render_header(struct yt_buf *b, const char *query) {
  yb_str(b,
         "<!doctype html><html><head><meta charset=\"utf-8\">"
         "<title>YouTube - CapyBrowser</title>"
         "<style>"
         "body{background:#0f0f0f;color:#f1f1f1;margin:0;padding:0;"
         "font-family:sans-serif;}"
         "a{color:#3ea6ff;text-decoration:none;}"
         "h1{color:#ffffff;font-size:18px;margin:8px 0 4px 0;}"
         "h2{color:#f1f1f1;font-size:16px;margin:8px 0;}"
         ".bar{display:flex;align-items:center;justify-content:space-between;"
         "background:#141414;padding:8px 14px;border-bottom:1px solid #282828;}"
         ".logo{color:#ffffff;font-size:18px;font-weight:bold;}"
         ".dot{color:#ff0033;font-weight:bold;}"
         ".search{display:flex;gap:8px;align-items:center;width:290px;}"
         ".search input{width:200px;background:#121212;color:#f1f1f1;"
         "border:1px solid #303030;border-radius:18px;padding:6px 12px;}"
         ".search button{background:#222222;color:#f1f1f1;"
         "border:1px solid #303030;border-radius:18px;padding:6px 12px;}"
         ".layout{display:flex;flex-wrap:wrap;gap:14px;padding:10px 14px;align-items:flex-start;}"
         ".primary{flex:1;min-width:540px;}"
         ".sidebar{width:340px;display:flex;flex-direction:column;gap:10px;}"
         ".player-wrap{width:640px;max-width:100%;background:#000000;border-radius:12px;overflow:hidden;}"
         ".info-box{background:#1a1a1a;border:1px solid #2a2a2a;"
         "border-radius:10px;padding:8px 12px;margin-top:6px;}"
         ".meta{color:#aaaaaa;font-size:13px;margin:4px 0;}"
         ".badge{color:#34d399;font-weight:bold;}"
         ".dl-btn{display:inline-block;background:#272727;color:#f1f1f1;"
         "border-radius:18px;padding:6px 14px;margin-top:8px;font-size:13px;}"
         ".card{display:flex;gap:10px;background:#181818;border-radius:10px;"
         "padding:8px;margin-bottom:8px;border:1px solid #242424;}"
         ".card-title{color:#f1f1f1;font-weight:bold;font-size:14px;}"
         ".grid{display:flex;flex-wrap:wrap;gap:14px;padding:16px 18px;}"
         ".tile{width:240px;background:#181818;border-radius:12px;"
         "padding:10px;border:1px solid #242424;}"
         "</style></head><body>"
         "<div class=\"bar\">"
         "<a class=\"logo\" href=\"https://www.youtube.com/\">"
         "<span class=\"dot\">&#9654;</span> YouTube</a>"
         "<form class=\"search\" action=\"https://www.youtube.com/results\" "
         "method=\"get\">"
         "<input type=\"search\" name=\"search_query\" "
         "placeholder=\"Pesquisar no YouTube\" value=\"");
  if (query) yb_html_esc(b, query);
  yb_str(b, "\"><button type=\"submit\">Buscar</button></form></div>");
}

static void yb_format_dur(struct yt_buf *b, uint32_t sec) {
  uint32_t h = sec / 3600u;
  uint32_t m = (sec % 3600u) / 60u;
  uint32_t s = sec % 60u;
  if (h > 0u) {
    yb_u32(b, h);
    yb_ch(b, ':');
    if (m < 10u) yb_ch(b, '0');
  }
  yb_u32(b, m);
  yb_ch(b, ':');
  if (s < 10u) yb_ch(b, '0');
  yb_u32(b, s);
}

static void yb_render_cards(struct yt_buf *b,
                            const struct browser_youtube_item *items,
                            size_t count, int grid_mode) {
  size_t i;
  for (i = 0u; i < count; ++i) {
    yb_str(b, grid_mode ? "<div class=\"tile\">" : "<div class=\"card\">");
    yb_str(b, "<a href=\"https://www.youtube.com/watch?v=");
    yb_html_esc(b, items[i].video_id);
    yb_str(b, grid_mode ? "\"><img width=\"220\" height=\"124\" alt=\""
                        : "\"><img width=\"144\" height=\"81\" alt=\"");
    yb_html_esc(b, items[i].title);
    yb_str(b, "\" src=\"");
    yb_html_esc(b, items[i].thumbnail_url);
    yb_str(b, "\"></a><div><a class=\"card-title\" "
              "href=\"https://www.youtube.com/watch?v=");
    yb_html_esc(b, items[i].video_id);
    yb_str(b, "\">");
    yb_html_esc(b, items[i].title);
    yb_str(b, "</a><p class=\"meta\">");
    if (items[i].channel[0]) yb_html_esc(b, items[i].channel);
    if (items[i].duration[0]) {
      yb_str(b, " | ");
      yb_html_esc(b, items[i].duration);
    }
    yb_str(b, "</p></div></div>");
  }
}

size_t browser_youtube_render_watch_html(const struct browser_youtube_video *v,
                                         const struct browser_youtube_item *related,
                                         size_t related_count, char *out_html,
                                         size_t out_cap) {
  struct yt_buf b;
  if (!v || !out_html || out_cap == 0u) return 0u;
  yb_init(&b, out_html, out_cap);
  yb_render_header(&b, 0);

  yb_str(&b, "<div class=\"layout\"><div class=\"primary\">"
             "<div class=\"player-wrap\">"
             "<video controls autoplay width=\"640\" height=\"360\"");
  if (v->poster_url[0]) {
    yb_str(&b, " poster=\"");
    yb_html_esc(&b, v->poster_url);
    yb_ch(&b, '"');
  }
  if (v->has_audio && v->audio_url[0]) {
    yb_str(&b, " data-audio-src=\"");
    yb_html_esc(&b, v->audio_url);
    yb_ch(&b, '"');
  }
  if (v->has_direct_mp4 && v->mp4_url[0]) {
    yb_str(&b, " src=\"");
    yb_html_esc(&b, v->mp4_url);
    yb_ch(&b, '"');
  } else if (v->has_storyboard && v->storyboard_url[0]) {
    yb_str(&b, " src=\"data:capy-storyboard;cols=");
    yb_u32(&b, v->sb_cols);
    yb_str(&b, ";rows=");
    yb_u32(&b, v->sb_rows);
    yb_str(&b, ";count=");
    yb_u32(&b, v->sb_count);
    yb_str(&b, ";ms=");
    yb_u32(&b, v->sb_interval_ms);
    yb_str(&b, ";url=");
    yb_html_esc(&b, v->storyboard_url);
    yb_ch(&b, '"');
  }
  yb_str(&b, "></video></div>");

  yb_str(&b, "<h1>");
  yb_html_esc(&b, v->title[0] ? v->title : "Video do YouTube");
  yb_str(&b, "</h1><div class=\"info-box\"><p class=\"meta\">");
  if (v->author[0]) {
    yb_str(&b, "<b>");
    yb_html_esc(&b, v->author);
    yb_str(&b, "</b> | ");
  }
  if (v->length_seconds > 0u) {
    yb_str(&b, "Duracao: ");
    yb_format_dur(&b, v->length_seconds);
    yb_str(&b, " | ");
  }
  if (v->view_count[0]) {
    yb_html_esc(&b, v->view_count);
    yb_str(&b, " views | ");
  }
  yb_str(&b, "<span class=\"badge\">Modo: ");
  if (v->has_direct_mp4) {
    yb_str(&b, v->video_is_adaptive ? "MP4/H.264 DASH" : "MP4/H.264");
    if (v->video_width > 0u && v->video_height > 0u) {
      yb_str(&b, " (");
      yb_u32(&b, v->video_width);
      yb_ch(&b, 'x');
      yb_u32(&b, v->video_height);
      yb_ch(&b, ')');
    }
    if (v->has_audio) yb_str(&b, " + AAC");
  } else if (v->has_storyboard) {
    yb_str(&b, "Storyboard Preview");
  } else {
    yb_str(&b, "Stream cifrado/protegido");
    if (v->playability_status[0] && !yt_eq_str(v->playability_status, "OK")) {
      yb_str(&b, " (");
      yb_html_esc(&b, v->playability_status);
      yb_ch(&b, ')');
    }
  }
  yb_str(&b, "</span></p>");

  if (v->has_direct_mp4 && v->mp4_url[0]) {
    yb_str(&b, "<a class=\"dl-btn\" href=\"");
    yb_html_esc(&b, v->mp4_url);
    yb_str(&b, "\" download=\"");
    yb_html_esc(&b, v->video_id[0] ? v->video_id : "video");
    yb_str(&b, ".mp4\">Baixar video MP4</a>");
  }
  yb_str(&b, "</div></div>");

  if (related && related_count > 0u) {
    yb_str(&b, "<div class=\"sidebar\"><h2>Videos relacionados</h2>");
    yb_render_cards(&b, related, related_count, 0);
    yb_str(&b, "</div>");
  }
  yb_str(&b, "</div></body></html>");
  return b.len;
}

size_t browser_youtube_render_feed_html(const char *query,
                                        const struct browser_youtube_item *items,
                                        size_t count, char *out_html,
                                        size_t out_cap) {
  struct yt_buf b;
  if (!out_html || out_cap == 0u) return 0u;
  yb_init(&b, out_html, out_cap);
  yb_render_header(&b, query);
  yb_str(&b, "<div style=\"padding:12px 18px 0 18px;\">");
  if (query && query[0]) {
    yb_str(&b, "<h1>Resultados para: ");
    yb_html_esc(&b, query);
    yb_str(&b, "</h1>");
  } else {
    yb_str(&b, "<h1>YouTube</h1>");
  }
  yb_str(&b, "</div>");
  if (items && count > 0u) {
    yb_str(&b, "<div class=\"grid\">");
    yb_render_cards(&b, items, count, 1);
    yb_str(&b, "</div>");
  } else {
    yb_str(&b, "<p class=\"meta\" style=\"padding:16px 18px;\">"
               "Nenhum video encontrado. Use a busca acima.</p>");
  }
  yb_str(&b, "</body></html>");
  return b.len;
}
