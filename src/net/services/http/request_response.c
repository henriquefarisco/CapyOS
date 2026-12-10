#include "internal/http_internal.h"

const char *http_find_header(const struct http_response *resp, const char *name) {
  if (!resp || !name) return NULL;
  for (uint32_t i = 0; i < resp->header_count; i++) {
    if (http_streq_ci(resp->headers[i].name, name)) {
      return resp->headers[i].value;
    }
  }
  return NULL;
}

void http_set_header_value(struct http_response *resp, const char *name,
                           const char *value) {
  if (!resp || !name || !value) return;
  for (uint32_t i = 0; i < resp->header_count; i++) {
    if (!http_streq_ci(resp->headers[i].name, name)) continue;
    http_strcpy(resp->headers[i].value, value, sizeof(resp->headers[i].value));
    return;
  }
}

static char *http_realloc_exact(char *buf, size_t cur_cap, size_t want_cap) {
  if (!buf || want_cap <= cur_cap) return buf;
  char *nb = (char *)kmalloc(want_cap);
  if (!nb) return NULL;
  http_memcpy(nb, buf, cur_cap);
  kfree(buf);
  return nb;
}

static int http_stream_direct_body(struct http_transport *transport,
                                   const struct http_request *req,
                                   struct http_response *resp,
                                   size_t initial_body, int *saw_eof,
                                   http_progress_fn progress, void *ctx) {
  size_t body_received = initial_body;
  if (resp->content_length_present &&
      resp->content_length > req->direct_body_cap) {
    return http_fail(HTTP_ERR_DESTINATION_TOO_SMALL);
  }
  resp->body = req->direct_body_buf;
  resp->body_in_direct_buf = 1u;
  resp->body_len = body_received;
  if (progress) progress(body_received, resp->content_length, ctx);

  for (;;) {
    if (resp->content_length_present && body_received >= resp->content_length) {
      return 0;
    }
    if (!resp->content_length_present && body_received >= req->direct_body_cap) {
      uint8_t probe = 0;
      int pr = http_transport_recv(transport, &probe, 1u);
      if (pr > 0) return http_fail(HTTP_ERR_DESTINATION_TOO_SMALL);
      if (pr < 0) return http_fail(HTTP_ERR_RECV);
      *saw_eof = 1;
      return 0;
    }
    size_t chunk = req->direct_body_cap - body_received;
    if (resp->content_length_present) {
      size_t rem = resp->content_length - body_received;
      if (chunk > rem) chunk = rem;
    }
    if (chunk > 65536u) chunk = 65536u;
    int r = http_transport_recv(transport, req->direct_body_buf + body_received, chunk);
    if (r < 0) return http_fail(HTTP_ERR_RECV);
    if (r == 0) {
      *saw_eof = 1;
      if (resp->content_length_present && body_received < resp->content_length) {
        return http_fail(HTTP_ERR_RECV);
      }
      return 0;
    }
    body_received += (size_t)r;
    resp->body_len = body_received;
    if (progress) progress(body_received, resp->content_length, ctx);
  }
}

int http_request_observed(const struct http_request *req, struct http_response *resp,
                          http_progress_fn progress, void *ctx) {
  uint32_t ip = 0;
  char request_buf[4096];
  int req_len;
  int result = 0;

  http_set_ok();
  if (!req || !resp) return http_fail(HTTP_ERR_INVALID_ARGUMENT);
  http_memset(resp, 0, sizeof(*resp));

  if (http_parse_ipv4_literal(req->host, &ip) != 0 &&
      dns_cache_lookup(req->host, &ip) != 0) {
    uint32_t resolved_ttl = 0;
    if (net_stack_dns_resolve(req->host, 3000, &ip, &resolved_ttl, NULL) != 0) {
      return http_fail(HTTP_ERR_DNS);
    }
    dns_cache_insert(req->host, ip, resolved_ttl);
  }

  req_len = http_build_request(req, request_buf, sizeof(request_buf));
  if (req_len <= 0) return http_fail(HTTP_ERR_SEND);

  for (int attempt = 0; attempt < 2; ++attempt) {
    struct http_transport transport;
    size_t recv_capacity = (req->direct_body_buf && req->direct_body_cap > 0u)
                               ? 16384u
                               : HTTP_RECV_BUF_SIZE;
    char *recv_buf = NULL;
    size_t total = 0;
    int header_done = 0;
    char *body_start = NULL;
    size_t header_end_offset = 0;
    size_t body_received = 0;
    int buffer_exhausted = 0;
    int saw_eof = 0;
    int can_retry_stale = 0;

    http_transport_reset(&transport);
    result = http_transport_connect(&transport, req, ip);
    if (result != 0) return result;
    can_retry_stale =
        (attempt == 0 && transport.reused &&
         (req->method == HTTP_GET || req->method == HTTP_HEAD));

    result = http_transport_send_all(&transport, request_buf, (size_t)req_len);
    if (result == 0 && req->body && req->body_len > 0u) {
      result = http_transport_send_all(&transport, req->body, req->body_len);
    }
    if (result != 0) {
      http_transport_close(&transport);
      if (can_retry_stale) {
        http_memset(resp, 0, sizeof(*resp));
        continue;
      }
      return result;
    }

    recv_buf = (char *)kmalloc(recv_capacity);
    if (!recv_buf) {
      http_transport_close(&transport);
      return http_fail(HTTP_ERR_NO_MEMORY);
    }

    while (1) {
      int r;
      if (total + 1u >= recv_capacity) {
        size_t new_capacity = recv_capacity;
        char *grown = http_grow_recv_buffer(recv_buf, recv_capacity, total + 2u,
                                            &new_capacity);
        if (!grown) {
          result = http_fail(recv_capacity >= HTTP_MAX_RESPONSE_SIZE
                                 ? HTTP_ERR_RESPONSE_TOO_LARGE
                                 : HTTP_ERR_NO_MEMORY);
          goto attempt_cleanup;
        }
        recv_buf = grown;
        recv_capacity = new_capacity;
        if (header_done) body_start = recv_buf + header_end_offset;
      }

      r = http_transport_recv(&transport, recv_buf + total,
                              recv_capacity - 1u - total);
      if (r < 0) {
        if (can_retry_stale && total == 0u) {
          kfree(recv_buf);
          recv_buf = NULL;
          http_transport_close(&transport);
          http_memset(resp, 0, sizeof(*resp));
          goto next_attempt;
        }
        result = http_fail(HTTP_ERR_RECV);
        goto attempt_cleanup;
      }
      if (r == 0) {
        saw_eof = 1;
        if (can_retry_stale && total == 0u) {
          kfree(recv_buf);
          recv_buf = NULL;
          http_transport_close(&transport);
          http_memset(resp, 0, sizeof(*resp));
          goto next_attempt;
        }
        break;
      }
      total += (size_t)r;
      recv_buf[total] = '\0';

      if (!header_done) {
        for (size_t i = 0u; i + 3u < total; i++) {
          if (recv_buf[i] == '\r' && recv_buf[i + 1u] == '\n' &&
              recv_buf[i + 2u] == '\r' && recv_buf[i + 3u] == '\n') {
            header_done = 1;
            header_end_offset = i + 4u;
            body_start = recv_buf + header_end_offset;
            if (http_parse_status_line(recv_buf, &resp->status_code) != 0) {
              result = http_fail(HTTP_ERR_RESPONSE_PARSE);
              goto attempt_cleanup;
            }
            http_store_headers(recv_buf, header_end_offset, resp);
            break;
          }
        }
      }

      if (header_done) {
        size_t body_received_now = total - header_end_offset;
        if (req->direct_body_buf && req->direct_body_cap > 0u &&
            req->method == HTTP_GET && resp->status_code == 200 &&
            !resp->chunked &&
            !http_encoding_requires_decode(http_find_header(resp, "Content-Encoding"))) {
          if (body_received_now > req->direct_body_cap) {
            result = http_fail(HTTP_ERR_DESTINATION_TOO_SMALL);
            goto attempt_cleanup;
          }
          if (body_received_now > 0u) {
            http_memcpy(req->direct_body_buf, body_start, body_received_now);
          }
          kfree(recv_buf);
          recv_buf = NULL;
          result = http_stream_direct_body(&transport, req, resp, body_received_now,
                                           &saw_eof, progress, ctx);
          goto attempt_cleanup;
        }
        if (resp->content_length_present && resp->content_length > 0u &&
            resp->content_length <= HTTP_MAX_RESPONSE_SIZE) {
          size_t exact_cap = header_end_offset + resp->content_length + 1u;
          if (exact_cap > recv_capacity) {
            char *pre = http_realloc_exact(recv_buf, recv_capacity, exact_cap);
            if (pre) {
              recv_buf = pre;
              recv_capacity = exact_cap;
              body_start = recv_buf + header_end_offset;
            }
          }
        }
        if (progress && !http_status_is_redirect(resp->status_code)) {
          progress(body_received_now, resp->content_length, ctx);
        }
        if (http_status_is_redirect(resp->status_code) &&
            resp->content_length == 0u && !resp->chunked) {
          break;
        }
        if (resp->content_length > 0u && body_received_now >= resp->content_length) {
          break;
        }
        if (resp->chunked && body_start &&
            http_chunked_complete((const uint8_t *)body_start, body_received_now)) {
          break;
        }
      }
    }

    buffer_exhausted = (total + 1u >= recv_capacity &&
                        recv_capacity >= HTTP_MAX_RESPONSE_SIZE);
    if (!header_done) {
      result = http_fail(buffer_exhausted ? HTTP_ERR_RESPONSE_TOO_LARGE
                                          : HTTP_ERR_RESPONSE_PARSE);
      goto attempt_cleanup;
    }

    body_received = total - header_end_offset;
    if ((resp->content_length > 0u && body_received < resp->content_length) ||
        (resp->chunked && body_start &&
         !http_chunked_complete((const uint8_t *)body_start, body_received))) {
      result = http_fail(HTTP_ERR_RECV);
      goto attempt_cleanup;
    }
    if (buffer_exhausted &&
        ((resp->content_length > 0u && body_received < resp->content_length) ||
         (resp->chunked && body_start &&
          !http_chunked_complete((const uint8_t *)body_start, body_received)) ||
         (!resp->chunked && resp->content_length == 0u))) {
      result = http_fail(HTTP_ERR_RESPONSE_TOO_LARGE);
      goto attempt_cleanup;
    }

    if (body_received > 0u && body_start) {
      const char *content_encoding;
      resp->body = (uint8_t *)kmalloc(body_received + 1u);
      if (!resp->body) {
        result = http_fail(HTTP_ERR_NO_MEMORY);
        goto attempt_cleanup;
      }
      http_memcpy(resp->body, body_start, body_received);
      resp->body[body_received] = '\0';
      resp->body_len = body_received;
      if (resp->chunked) {
        size_t decoded_len = resp->body_len;
        if (http_decode_chunked_body(resp->body, &decoded_len) != 0) {
          http_response_free(resp);
          result = http_fail(HTTP_ERR_RESPONSE_PARSE);
          goto attempt_cleanup;
        }
        resp->body_len = decoded_len;
      }

      content_encoding = http_find_header(resp, "Content-Encoding");
      if (http_encoding_requires_decode(content_encoding)) {
        uint8_t *decoded_body = NULL;
        size_t decoded_len = 0;
        int decode_rc = http_encoding_decode_body(content_encoding, resp->body,
                                                  resp->body_len,
                                                  HTTP_MAX_RESPONSE_SIZE,
                                                  &decoded_body, &decoded_len);
        if (decode_rc != HTTP_ENCODING_OK) {
          http_response_free(resp);
          if (decode_rc == HTTP_ENCODING_ERR_NO_MEMORY) {
            result = http_fail(HTTP_ERR_NO_MEMORY);
          } else if (decode_rc == HTTP_ENCODING_ERR_TOO_LARGE) {
            result = http_fail(HTTP_ERR_RESPONSE_TOO_LARGE);
          } else {
            result = http_fail(HTTP_ERR_RESPONSE_ENCODING);
          }
          goto attempt_cleanup;
        }
        kfree(resp->body);
        resp->body = decoded_body;
        resp->body_len = decoded_len;
        resp->content_length = decoded_len;
        http_set_header_value(resp, "Content-Encoding", "identity");
      }
    }

    http_set_ok();
  attempt_cleanup:
    if (recv_buf) {
      kfree(recv_buf);
      recv_buf = NULL;
    }
    if (result != 0 && resp->body_in_direct_buf) {
      resp->body = NULL;
      resp->body_len = 0u;
      resp->body_in_direct_buf = 0u;
    }
    if (result == 0 && !saw_eof && transport.socket_fd >= 0 &&
        http_connection_should_pool(req, resp)) {
      http_pool_store(req->host, req->port, req->use_tls,
                      transport.socket_fd, transport.tls);
      transport.socket_fd = -1;
      transport.tls = NULL;
    }
    http_transport_close(&transport);
    return result;
  next_attempt:
    continue;
  }
  return result;
}

int http_request(const struct http_request *req, struct http_response *resp) {
  return http_request_observed(req, resp, NULL, NULL);
}
