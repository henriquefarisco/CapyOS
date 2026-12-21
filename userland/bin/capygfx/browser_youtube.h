/*
 * userland/bin/capygfx/browser_youtube.h — Pure freestanding YouTube URL
 * detector, ytInitialPlayerResponse / Innertube / ytInitialData extractor,
 * storyboard spec parser, and clean CapyBrowser HTML synthesizer.
 *
 * Zero libc, zero malloc, strictly bounded caller-owned buffers.
 * Host-testable and ring-3 linkable.
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_YOUTUBE_H
#define CAPYOS_CAPYGFX_BROWSER_YOUTUBE_H

#include <stddef.h>
#include <stdint.h>

#define BROWSER_YT_ID_LEN 11u
#define BROWSER_YT_URL_MAX 2048u

struct browser_youtube_video {
  char video_id[16];
  char title[256];
  char author[128];
  char view_count[32];
  char playability_status[64];
  uint32_t length_seconds;
  char poster_url[256];
  char mp4_url[BROWSER_YT_URL_MAX];
  char audio_url[BROWSER_YT_URL_MAX];
  char storyboard_spec[512];
  char storyboard_url[BROWSER_YT_URL_MAX];
  uint32_t video_width;
  uint32_t video_height;
  uint32_t video_itag;
  uint32_t audio_itag;
  uint32_t sb_cols;
  uint32_t sb_rows;
  uint32_t sb_count;
  uint32_t sb_interval_ms;
  int has_direct_mp4;
  int has_audio;
  int video_is_adaptive;
  int has_cipher_only;
  int has_storyboard;
};

enum browser_youtube_client {
  BROWSER_YT_CLIENT_ANDROID = 0,
  BROWSER_YT_CLIENT_IOS = 1
};

struct browser_youtube_innertube_req {
  char url[320];
  char body[512];
  char user_agent[160];
  char client_name_hdr[8];
  char client_version_hdr[32];
};

struct browser_youtube_item {
  char video_id[16];
  char title[200];
  char channel[128];
  char duration[24];
  char thumbnail_url[256];
};

/* Return 1 if `url` targets youtube.com, www.youtube.com, m.youtube.com, or
 * youtu.be (strict host boundary check), 0 otherwise. */
int browser_youtube_is_url(const char *url);

/* Extract an 11-char YouTube video ID from /watch?v=..., /shorts/...,
 * /embed/..., /live/..., or youtu.be/... into out_id. Returns 1 on success. */
int browser_youtube_extract_video_id(const char *url, char *out_id, size_t cap);

/* Build an Innertube /youtubei/v1/player POST request URL and JSON body for
 * `video_id`. Returns 0 on success, -1 on invalid ID or insufficient buffer. */
int browser_youtube_build_innertube_request(const char *video_id, char *url_out,
                                            size_t url_cap, char *body_out,
                                            size_t body_cap);

/* Extract INNERTUBE_API_KEY from YouTube watch HTML. Returns 1 if found. */
int browser_youtube_extract_api_key(const char *html, size_t html_len,
                                    char *out_key, size_t key_cap);

/* Build an authenticated InnerTube player request for ANDROID (20.10.38) or
 * IOS (20.10.4) with matching User-Agent and X-YouTube-Client-* headers. */
int browser_youtube_build_innertube_request_ex(
    const char *video_id, const char *api_key,
    enum browser_youtube_client client,
    struct browser_youtube_innertube_req *out);

/* Parse YouTube watch HTML (locating ytInitialPlayerResponse) OR raw Innertube
 * player JSON directly into `out`. Unescapes \u0026 -> &, extracts progressive
 * MP4 stream (preferring itag=18) and storyboard sprite preview metadata.
 * Returns 0 on success, -1 on failure. */
int browser_youtube_parse_player_json(const char *src, size_t src_len,
                                      struct browser_youtube_video *out);

/* Parse ytInitialData from YouTube home, search (/results), or watch HTML to
 * extract video cards (`videoRenderer` / `compactVideoRenderer`).
 * Returns 0 on success with *out_count set, -1 on invalid arguments. */
int browser_youtube_parse_search_html(const char *html, size_t html_len,
                                      struct browser_youtube_item *items,
                                      size_t max_items, size_t *out_count);

/* Synthesize clean, HTML-escaped CapyBrowser watch page with search form,
 * <video> player (MP4 or storyboard preview URI), honest stream-mode badge,
 * optional MP4 download link, and clickable related video cards.
 * Returns written byte length (excluding NUL). */
size_t browser_youtube_render_watch_html(const struct browser_youtube_video *v,
                                         const struct browser_youtube_item *related,
                                         size_t related_count, char *out_html,
                                         size_t out_cap);

/* Synthesize clean YouTube search/home feed page with search form and clickable
 * thumbnail video cards. Returns written byte length (excluding NUL). */
size_t browser_youtube_render_feed_html(const char *query,
                                        const struct browser_youtube_item *items,
                                        size_t count, char *out_html,
                                        size_t out_cap);

#endif /* CAPYOS_CAPYGFX_BROWSER_YOUTUBE_H */
