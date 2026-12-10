#ifndef NET_HTTP_H
#define NET_HTTP_H

#include <stdint.h>
#include <stddef.h>

/* HTTP buffer sizing.
 *
 * Real-world redirect chains (notably GitHub Release downloads served
 * via release-assets.githubusercontent.com with SAS query strings or
 * JWT-wrapped tokens) routinely produce 1500-1800 byte URLs and
 * 1500-1800 byte `Location:` headers. HTTP_MAX_URL and HTTP_MAX_PATH
 * therefore sit at 2048 to accommodate two doublings of the median
 * SAS URL we observe in production. `Location:` is parsed into a
 * dedicated, untruncated `http_response.location` buffer (see below),
 * so HTTP_MAX_HEADER_VALUE only governs *other* headers and can stay
 * small (Content-Type, ETag, ...) and HTTP_MAX_HEADERS is reduced
 * from 24 to 16 to compensate for the larger path/url buffers in
 * `struct http_request`.
 */
#define HTTP_MAX_URL       2048
#define HTTP_MAX_HOST      192
#define HTTP_MAX_PATH      2048
#define HTTP_MAX_HEADERS   16
#define HTTP_MAX_HEADER_VALUE 256
#define HTTP_RECV_BUF_SIZE 131072
/* Must cover CAPYPKG_PAYLOAD_MAX so GitHub Release assets that are valid
 * package payloads do not fail inside the HTTP layer before capypkg can
 * verify and install them. */
#define HTTP_MAX_RESPONSE_SIZE (8 * 1024 * 1024)

enum http_method {
  HTTP_GET = 0,
  HTTP_POST,
  HTTP_PUT,
  HTTP_DELETE,
  HTTP_HEAD
};

enum http_state {
  HTTP_STATE_IDLE = 0,
  HTTP_STATE_CONNECTING,
  HTTP_STATE_SENDING,
  HTTP_STATE_RECEIVING_HEADERS,
  HTTP_STATE_RECEIVING_BODY,
  HTTP_STATE_COMPLETE,
  HTTP_STATE_ERROR
};

struct http_header {
  char name[64];
  char value[HTTP_MAX_HEADER_VALUE];
};

struct http_response {
  int status_code;
  struct http_header headers[HTTP_MAX_HEADERS];
  uint32_t header_count;
  /* Dedicated, untruncated copy of the `Location:` response header
   * (empty string if absent). Populated by http_store_headers in
   * parallel with the generic headers[] array, so the redirect
   * handler in http_get can consume the full URL even when the
   * GitHub Release / Azure SAS chain emits a 1500+ byte target. */
  char location[HTTP_MAX_URL];
  uint8_t *body;
  size_t body_len;
  size_t content_length;
  /* Critical framing/connection headers are tracked independently from
   * headers[].  The generic collection is intentionally bounded, but these
   * values must remain available even when a server sends more than
   * HTTP_MAX_HEADERS fields before them. */
  int content_length_present;
  int connection_close;
  int connection_keep_alive;
  int chunked;
  uint8_t http_minor_version;
  uint8_t body_in_direct_buf;
  /* The transport delivered a valid prefix but the caller's bounded body
   * buffer was full.  Consumers may render that prefix in compatibility mode,
   * but caches must never persist it as a complete representation. */
  int truncated;
};

struct http_request {
  enum http_method method;
  char host[HTTP_MAX_HOST];
  char path[HTTP_MAX_PATH];
  uint16_t port;
  int use_tls;
  struct http_header headers[HTTP_MAX_HEADERS];
  uint32_t header_count;
  const uint8_t *body;
  size_t body_len;
  uint32_t timeout_ms;
  uint8_t *direct_body_buf;
  size_t direct_body_cap;
};

struct http_client {
  int socket_fd;
  void *tls_ctx;
  enum http_state state;
  struct http_response response;
  uint8_t *recv_buf;
  uint32_t recv_capacity;
  uint32_t recv_len;
  int error;
};

/* Byte-level download progress observer.
 *
 * `received` is the number of response-body bytes received so far and
 * `total` is the advertised Content-Length when known (0 for chunked
 * transfers or responses without a Content-Length). Invoked from the
 * receive loop of the observed request as its body streams in. */
typedef void (*http_progress_fn)(size_t received, size_t total, void *ctx);

int http_init(void);
int http_request(const struct http_request *req, struct http_response *resp);
int http_get(const char *url, struct http_response *resp);
int http_download(const char *url, uint8_t *buffer, size_t buffer_size,
                  size_t *out_len);
/* Require TLS on the initial request and every redirect. The return value
 * reports success or failure without updating http_last_status_code(). */
int http_download_https(const char *url, uint8_t *buffer, size_t buffer_size,
                        size_t *out_len);
/* Require TLS on all hops and report byte-level download progress. */
int http_download_https_progress(const char *url, uint8_t *buffer,
                                 size_t buffer_size, size_t *out_len,
                                 http_progress_fn cb, void *ctx);
/* Identical to http_download but reports byte-level progress through
 * `cb` (when non-NULL) as the payload streams in. */
int http_download_progress(const char *url, uint8_t *buffer,
                           size_t buffer_size, size_t *out_len,
                           http_progress_fn cb, void *ctx);
int http_last_error(void);
/* Final non-zero HTTP status observed by http_download, or 0 when the failure
 * happened before a response was received. */
int http_last_status_code(void);
const char *http_error_string(int error);
void http_response_free(struct http_response *resp);
int http_parse_url(const char *url, char *host, size_t host_len,
                   char *path, size_t path_len, uint16_t *port, int *use_tls);
const char *http_find_header(const struct http_response *resp, const char *name);

#endif /* NET_HTTP_H */
