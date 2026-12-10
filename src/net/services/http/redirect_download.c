#include "internal/http_internal.h"

int http_resolve_location(const struct http_request *base,
                          const char *location,
                          char *out, size_t out_size) {
  size_t pos = 0;
  if (!base || !location || !out || out_size < 16) return -1;

  if (http_strncmp(location, "http://", 7) == 0 ||
      http_strncmp(location, "https://", 8) == 0) {
    http_strcpy(out, location, out_size);
    return out[0] ? 0 : -1;
  }

  if (location[0] == '/' && location[1] == '/') {
    if (http_buf_append_str(out, out_size, &pos,
                            base->use_tls ? "https:" : "http:") != 0) return -1;
    if (http_buf_append_str(out, out_size, &pos, location) != 0) return -1;
    out[pos] = '\0';
    return 0;
  }

  if (http_buf_append_str(out, out_size, &pos,
                          base->use_tls ? "https://" : "http://") != 0) return -1;
  if (http_buf_append_str(out, out_size, &pos, base->host) != 0) return -1;
  if (!http_is_default_port(base)) {
    if (http_buf_append_char(out, out_size, &pos, ':') != 0) return -1;
    if (http_buf_append_u32(out, out_size, &pos, base->port) != 0) return -1;
  }

  if (location[0] == '/') {
    if (http_buf_append_str(out, out_size, &pos, location) != 0) return -1;
  } else {
    const char *base_path = base->path[0] ? base->path : "/";
    size_t base_len = http_strlen(base_path);
    size_t cut = base_len;
    while (cut > 0 && base_path[cut - 1] != '/') cut--;
    if (cut == 0) {
      if (http_buf_append_char(out, out_size, &pos, '/') != 0) return -1;
    } else {
      for (size_t i = 0; i < cut; i++) {
        if (http_buf_append_char(out, out_size, &pos, base_path[i]) != 0) return -1;
      }
    }
    if (http_buf_append_str(out, out_size, &pos, location) != 0) return -1;
  }

  out[pos] = '\0';
  return 0;
}

int http_status_is_redirect(int status) {
  return status == 301 || status == 302 || status == 303 ||
         status == 307 || status == 308;
}

static int http_get_following_ex(const char *url, struct http_response *resp,
                                 int require_tls, uint8_t *direct_buf,
                                 size_t direct_cap, http_progress_fn progress,
                                 void *ctx) {
  if (!url || !resp) return http_fail(HTTP_ERR_INVALID_ARGUMENT);

  struct http_request *req = (struct http_request *)kmalloc(sizeof(*req));
  char *next_url = (char *)kmalloc(HTTP_MAX_URL);
  char *resolved = (char *)kmalloc(HTTP_MAX_URL);
  const int max_hops = 5;
  int result;

  if (!req || !next_url || !resolved) {
    if (req) kfree(req);
    if (next_url) kfree(next_url);
    if (resolved) kfree(resolved);
    return http_fail(HTTP_ERR_NO_MEMORY);
  }

  http_memset(resp, 0, sizeof(*resp));
  http_strcpy(next_url, url, HTTP_MAX_URL);

  for (int hop = 0; hop <= max_hops; hop++) {
    http_memset(req, 0, sizeof(*req));
    req->method = HTTP_GET;
    req->timeout_ms = 60000;
    http_strcpy(req->headers[0].name, "Connection", sizeof(req->headers[0].name));
    http_strcpy(req->headers[0].value, "keep-alive", sizeof(req->headers[0].value));
    req->header_count = 1u;
    req->direct_body_buf = direct_buf;
    req->direct_body_cap = direct_cap;

    result = http_parse_url(next_url, req->host, HTTP_MAX_HOST, req->path, HTTP_MAX_PATH,
                            &req->port, &req->use_tls);
    if (result != 0) goto out;
    if (require_tls && !req->use_tls) {
      result = http_fail(hop ? HTTP_ERR_BAD_REDIRECT : HTTP_ERR_INVALID_URL);
      goto out;
    }

    int rc = http_request_observed(req, resp, progress, ctx);
    if (rc != 0) { result = rc; goto out; }

    if (!http_status_is_redirect(resp->status_code)) {
      result = 0; goto out;
    }
    if (hop == max_hops) {
      http_response_free(resp);
      result = http_fail(HTTP_ERR_REDIRECT_LIMIT);
      goto out;
    }

    /* Read the redirect target from resp->location (HTTP_MAX_URL
     * bytes, full SAS/JWT preserved) instead of the generic
     * headers[].value (256 bytes, would truncate the URL and
     * silently corrupt the next hop). Fall back to the generic
     * header array only when the dedicated buffer is empty, which
     * happens on responses without a Location header. */
    const char *location = resp->location[0]
                               ? resp->location
                               : http_find_header(resp, "Location");
    if (!location || !location[0]) {
      result = 0; goto out;
    }

    if (http_resolve_location(req, location, resolved, HTTP_MAX_URL) != 0) {
      http_response_free(resp);
      result = http_fail(HTTP_ERR_BAD_REDIRECT);
      goto out;
    }

    http_response_free(resp);
    http_strcpy(next_url, resolved, HTTP_MAX_URL);
  }

  result = http_fail(HTTP_ERR_REDIRECT_LIMIT);
out:
  kfree(req);
  kfree(next_url);
  kfree(resolved);
  return result;
}

int http_get(const char *url, struct http_response *resp) {
  return http_get_following_ex(url, resp, 0, NULL, 0u, NULL, NULL);
}

static int http_download_following(const char *url, uint8_t *buffer, size_t buffer_size,
                                   size_t *out_len, int require_tls,
                                   http_progress_fn progress, void *ctx) {
  if (!require_tls) g_http_last_status_code = 0;
  if (out_len) *out_len = 0;
  /* Worker tasks have a 16 KiB stack. The 7 KiB response otherwise
   * overlaps nested HTTP/TCP/TLS frames on the download path. */
  struct http_response *resp = kmalloc(sizeof(*resp));
  if (!resp) return http_fail(HTTP_ERR_NO_MEMORY);

  int rc = http_get_following_ex(url, resp, require_tls, buffer, buffer_size,
                                 progress, ctx);
  if (rc == 0) {
    if (!require_tls) g_http_last_status_code = resp->status_code;
    if (resp->status_code != 200) {
      rc = http_fail(HTTP_ERR_STATUS);
    } else if (resp->body_len > buffer_size) {
      rc = http_fail(HTTP_ERR_DESTINATION_TOO_SMALL);
    } else {
      if (!resp->body_in_direct_buf && resp->body && resp->body_len > 0) {
        http_memcpy(buffer, resp->body, resp->body_len);
      }
      if (out_len) *out_len = resp->body_len;
    }
    http_response_free(resp);
  } else {
    rc = -1;
  }
  kfree(resp);
  return rc;
}

int http_download(const char *url, uint8_t *buffer, size_t buffer_size,
                  size_t *out_len) {
  return http_download_following(url, buffer, buffer_size, out_len, 0, NULL, NULL);
}

int http_download_https(const char *url, uint8_t *buffer, size_t buffer_size,
                        size_t *out_len) {
  return http_download_following(url, buffer, buffer_size, out_len, 1, NULL, NULL);
}

int http_download_https_progress(const char *url, uint8_t *buffer,
                                 size_t buffer_size, size_t *out_len,
                                 http_progress_fn cb, void *ctx) {
  return http_download_following(url, buffer, buffer_size, out_len, 1, cb, ctx);
}

int http_download_progress(const char *url, uint8_t *buffer,
                           size_t buffer_size, size_t *out_len,
                           http_progress_fn cb, void *ctx) {
  return http_download_following(url, buffer, buffer_size, out_len, 0, cb, ctx);
}

void http_response_free(struct http_response *resp) {
  if (resp) {
    if (resp->body && !resp->body_in_direct_buf) {
      kfree(resp->body);
    }
    resp->body = NULL;
    resp->body_len = 0;
    resp->body_in_direct_buf = 0;
    resp->http_minor_version = 0;
    resp->content_length = 0;
    resp->content_length_present = 0;
    resp->connection_close = 0;
    resp->connection_keep_alive = 0;
    resp->header_count = 0;
    resp->chunked = 0;
    resp->truncated = 0;
    /* Clear the redirect target so a follow-up http_get on this
     * same resp cannot pick up a stale Location from a previous
     * hop if the second request's Location header is missing. */
    resp->location[0] = '\0';
  }
}
