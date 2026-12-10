#include "internal/http_internal.h"

int g_http_last_error = HTTP_OK;
int g_http_last_status_code = 0;

int http_last_error(void) {
  return g_http_last_error;
}

int http_last_status_code(void) {
  return g_http_last_status_code;
}

const char *http_error_string(int error) {
  switch (error < 0 ? -error : error) {
    case HTTP_OK: return "ok";
    case HTTP_ERR_INVALID_ARGUMENT: return "invalid argument";
    case HTTP_ERR_INVALID_URL: return "invalid url";
    case HTTP_ERR_DNS: return "dns resolution failed";
    case HTTP_ERR_SOCKET: return "socket creation failed";
    case HTTP_ERR_CONNECT: return "connection failed";
    case HTTP_ERR_TLS: return "tls handshake failed";
    case HTTP_ERR_SEND: return "request send failed";
    case HTTP_ERR_RECV: return "response receive failed";
    case HTTP_ERR_RESPONSE_TOO_LARGE: return "response too large";
    case HTTP_ERR_RESPONSE_ENCODING: return "unsupported response encoding";
    case HTTP_ERR_RESPONSE_PARSE: return "response parse failed";
    case HTTP_ERR_NO_MEMORY: return "out of memory";
    case HTTP_ERR_REDIRECT_LIMIT: return "too many redirects";
    case HTTP_ERR_BAD_REDIRECT: return "invalid redirect target";
    case HTTP_ERR_STATUS: return "unexpected http status";
    case HTTP_ERR_DESTINATION_TOO_SMALL: return "download buffer too small";
    default: return "network error";
  }
}

void http_store_headers(const char *headers, size_t len,
                        struct http_response *resp) {
  size_t pos = 0;
  if (!headers || !resp) return;
  resp->header_count = 0;
  resp->location[0] = '\0';
  resp->content_length = 0;
  resp->content_length_present = 0;
  resp->connection_close = 0;
  resp->connection_keep_alive = 0;
  resp->chunked = 0;
  resp->http_minor_version = 0;
  if (len >= 8 && http_strncmp(headers, "HTTP/1.", 7) == 0 &&
      headers[7] >= '0' && headers[7] <= '9') {
    resp->http_minor_version = (uint8_t)(headers[7] - '0');
  }
  while (pos + 1 < len) {
    if (headers[pos] == '\r' && headers[pos + 1] == '\n') {
      pos += 2;
      break;
    }
    pos++;
  }
  /* Parse every header line.  Only the generic headers[] collection is
   * bounded; framing and connection metadata below must not disappear just
   * because a server placed it after the first HTTP_MAX_HEADERS fields. */
  while (pos + 1 < len) {
    size_t line_start = pos;
    size_t line_end = pos;
    size_t colon = 0;
    struct http_header parsed;
    if (headers[pos] == '\r' && headers[pos + 1] == '\n') break;
    while (line_end + 1 < len &&
           !(headers[line_end] == '\r' && headers[line_end + 1] == '\n')) {
      line_end++;
    }
    colon = line_start;
    while (colon < line_end && headers[colon] != ':') colon++;
    if (colon < line_end) {
      size_t name_len = colon - line_start;
      size_t value_start = colon + 1;
      size_t full_value_len = 0;
      size_t value_len = 0;
      size_t name_copy_len = name_len;
      while (value_start < line_end && headers[value_start] == ' ') value_start++;
      full_value_len = line_end - value_start;
      value_len = full_value_len;
      http_memset(&parsed, 0, sizeof(parsed));
      if (name_copy_len >= sizeof(parsed.name)) {
        name_copy_len = sizeof(parsed.name) - 1;
      }
      if (value_len >= sizeof(parsed.value)) value_len = sizeof(parsed.value) - 1;
      /* Strip non-printable bytes from header name and value during
       * storage. RFC 7230 §3.2.6 forbids control characters in
       * field-content; some real servers emit them anyway and a
       * hostile one could ship `Content-Type: text/html\x1b[2J...`
       * or `Location: https://x.com/\x1b[2J...`. cmd_net_query
       * echoes both directly via shell_print -> vga_write -> serial,
       * so an unfiltered control byte would land in a terminal
       * emulator as an ANSI escape. Replace each control byte / DEL
       * with '?' so the header text remains readable and length-
       * stable for downstream parsers that already key on prefixes
       * (Content-Length digits, "chunked" substring, etc). */
      for (size_t i = 0; i < name_copy_len; i++) {
        unsigned char nc = (unsigned char)headers[line_start + i];
        parsed.name[i] = (nc <= 0x20u || nc == 0x7Fu) ? '?' : (char)nc;
      }
      parsed.name[name_copy_len] = '\0';
      for (size_t i = 0; i < value_len; i++) {
        unsigned char vc = (unsigned char)headers[value_start + i];
        parsed.value[i] = (vc < 0x20u || vc == 0x7Fu) ? '?' : (char)vc;
      }
      parsed.value[value_len] = '\0';

      if (http_streq_ci(parsed.name, "Content-Length")) {
        resp->content_length = http_parse_content_length(parsed.value);
        resp->content_length_present = 1;
      }
      if (http_streq_ci(parsed.name, "Connection")) {
        if (http_contains_ci(parsed.value, "close")) {
          resp->connection_close = 1;
        }
        if (http_contains_ci(parsed.value, "keep-alive")) {
          resp->connection_keep_alive = 1;
        }
      }
      if (http_streq_ci(parsed.name, "Transfer-Encoding") &&
          http_contains_ci(parsed.value, "chunked")) {
        resp->chunked = 1;
      }
      /* Capture the full Location header value into the dedicated
       * resp->location buffer (HTTP_MAX_URL chars). The generic
       * headers[].value array is intentionally capped at
       * HTTP_MAX_HEADER_VALUE (256), which is way smaller than a
       * GitHub Release / Azure SAS redirect target (~1700 bytes).
       * Without this dedicated copy the redirect handler in
       * http_get would consume a truncated URL, the next hop would
       * send a request with a half-signature/half-jwt, the upstream
       * would close the connection without responding, and the
       * caller would see HTTP_ERR_RECV (rc=-6 "response receive
       * failed") with no actionable diagnostic. */
      if (http_streq_ci(parsed.name, "Location") &&
          resp->location[0] == '\0') {
        size_t loc_len = full_value_len;
        if (loc_len >= sizeof(resp->location)) {
          loc_len = sizeof(resp->location) - 1u;
        }
        for (size_t i = 0; i < loc_len; i++) {
          unsigned char vc = (unsigned char)headers[value_start + i];
          resp->location[i] = (vc < 0x20u || vc == 0x7Fu) ? '?' : (char)vc;
        }
        resp->location[loc_len] = '\0';
      }
      if (resp->header_count < HTTP_MAX_HEADERS) {
        resp->headers[resp->header_count++] = parsed;
      }
    }
    pos = line_end;
    if (pos + 1 < len && headers[pos] == '\r' && headers[pos + 1] == '\n') pos += 2;
  }
}

char *http_grow_recv_buffer(char *buf, size_t current_capacity,
                            size_t min_capacity, size_t *new_capacity_out) {
  size_t new_capacity = current_capacity;
  char *new_buf = NULL;
  if (!buf || !new_capacity_out) return NULL;
  if (min_capacity <= current_capacity) {
    *new_capacity_out = current_capacity;
    return buf;
  }
  while (new_capacity < min_capacity && new_capacity < HTTP_MAX_RESPONSE_SIZE) {
    new_capacity *= 2;
    if (new_capacity > HTTP_MAX_RESPONSE_SIZE) {
      new_capacity = HTTP_MAX_RESPONSE_SIZE;
      break;
    }
  }
  if (new_capacity < min_capacity || new_capacity <= current_capacity) return NULL;
  new_buf = (char *)kmalloc(new_capacity);
  if (!new_buf) return NULL;
  http_memcpy(new_buf, buf, current_capacity);
  kfree(buf);
  *new_capacity_out = new_capacity;
  return new_buf;
}
