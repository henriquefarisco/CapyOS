#include "internal/http_internal.h"
#include "net/https_stream.h"
#include "security/tls_poll.h"

#include "arch/x86_64/timebase.h"

#define STREAM_BUFFER_BYTES 16384u
#define STREAM_IDLE_US 15000000u
#define STREAM_REDIRECT_LIMIT 5u

enum stream_state {
    STREAM_IDLE, STREAM_OPEN, STREAM_CONNECT, STREAM_HANDSHAKE,
    STREAM_SEND, STREAM_HEADERS, STREAM_BODY, STREAM_COMPLETE
};

struct stream_headers {
    char location[HTTP_MAX_URL];
    size_t length, first, last, total;
    int has_length, range, chunked, keepalive, close, encoding;
    int status;
};

struct https_stream {
    struct http_request request;
    struct tls_config config;
    struct tls_context *tls;
    char origin[HTTP_MAX_HOST];
    uint16_t port;
    int socket;
    enum stream_state state;
    unsigned redirects;
    unsigned syn_retries;
    uint64_t deadline, next_syn;
    size_t offset, remaining, sent, request_size, read_at, read_end;
    int bounded, keepalive, chunked, chunk_crlf;
    size_t chunk_left;
    char request_bytes[4096];
    char url[HTTP_MAX_URL];
    uint8_t buffer[STREAM_BUFFER_BYTES];
};

static void stream_drop_connection(struct https_stream *s) {
    if (s->tls) tls_free(s->tls);
    if (s->socket >= 0) socket_close(s->socket);
    s->tls = NULL;
    s->socket = -1;
}

struct https_stream *https_stream_create(const struct tls_config *config) {
    struct https_stream *s = kmalloc(sizeof(*s));
    if (!s) return NULL;
    http_memset(s, 0, sizeof(*s));
    s->socket = -1;
    if (config) s->config = *config;
    s->config.verify_peer = 1;
    return s;
}

void https_stream_cancel(struct https_stream *s) {
    stream_drop_connection(s);
    s->state = STREAM_IDLE;
}

void https_stream_destroy(struct https_stream *s) {
    if (!s) return;
    https_stream_cancel(s);
    kfree(s);
}

static int stream_prepare_request(struct https_stream *s) {
    struct http_request *req = &s->request;
    http_memset(req, 0, sizeof(*req));
    req->method = HTTP_GET;
    if (http_parse_url(s->url, req->host, sizeof(req->host), req->path,
                       sizeof(req->path), &req->port, &req->use_tls) != 0 ||
        !req->use_tls) return -1;

    http_strcpy(req->headers[0].name, "Connection", sizeof(req->headers[0].name));
    http_strcpy(req->headers[0].value, "keep-alive", sizeof(req->headers[0].value));
    req->header_count = 1;
    if (s->offset) {
        struct http_header *range = &req->headers[req->header_count++];
        size_t pos = 0;
        http_strcpy(range->name, "Range", sizeof(range->name));
        if (http_buf_append_str(range->value, sizeof(range->value), &pos, "bytes=") ||
            http_buf_append_u32(range->value, sizeof(range->value), &pos, (uint32_t)s->offset) ||
            http_buf_append_char(range->value, sizeof(range->value), &pos, '-')) return -1;
        range->value[pos] = '\0';
    }
    int length = http_build_request(req, s->request_bytes, sizeof(s->request_bytes));
    if (length <= 0) return -1;
    s->request_size = (size_t)length;
    s->sent = 0;
    s->read_at = s->read_end = 0;
    if (s->tls && s->port == req->port && http_streq_ci(s->origin, req->host) &&
        socket_tcp_is_idle_established(s->socket)) {
        s->state = STREAM_SEND;
    } else {
        stream_drop_connection(s);
        s->state = STREAM_OPEN;
    }
    s->deadline = x64_timebase_now_us() + STREAM_IDLE_US;
    return 0;
}

int https_stream_start(struct https_stream *s, const char *url, size_t offset) {
    if (!url || http_strlen(url) >= HTTP_MAX_URL || offset >= HTTP_MAX_RESPONSE_SIZE ||
        (s->state != STREAM_IDLE && s->state != STREAM_COMPLETE)) return -1;
    s->offset = offset;
    s->redirects = 0;
    http_strcpy(s->url, url, sizeof(s->url));
    return stream_prepare_request(s);
}

static int stream_open(struct https_stream *s, uint64_t now) {
    uint32_t ip;
    const struct http_request *req = &s->request;
    if (http_parse_ipv4_literal(req->host, &ip) != 0 &&
        dns_cache_lookup(req->host, &ip) != 0) {
        uint32_t ttl;
        if (net_stack_dns_resolve(req->host, 3000, &ip, &ttl, NULL) != 0) return -1;
        dns_cache_insert(req->host, ip, ttl);
    }
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = __builtin_bswap16(req->port),
        .sin_addr = __builtin_bswap32(ip),
    };
    s->socket = socket_create(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s->socket < 0 || socket_connect_start(s->socket, &address) != 0) return -1;
    s->syn_retries = 0;
    s->next_syn = now + 1000000u;
    s->state = STREAM_CONNECT;
    return 0;
}

static int same_field(const char *start, const char *end, const char *word) {
    while (start < end && *word && http_tolower(*start) == http_tolower(*word)) {
        ++start;
        ++word;
    }
    return start == end && !*word;
}

static int number(const char **cursor, const char *end, size_t *out) {
    const char *p = *cursor;
    if (p == end || *p < '0' || *p > '9') return -1;
    size_t value = 0;
    while (p < end && *p >= '0' && *p <= '9') {
        if (value > (HTTP_MAX_RESPONSE_SIZE - (size_t)(*p - '0')) / 10u) return -1;
        value = value * 10u + (size_t)(*p++ - '0');
    }
    *cursor = p;
    *out = value;
    return 0;
}

static int parse_range(const char *p, const char *end, struct stream_headers *h) {
    if (h->range || end - p < 6 || !same_field(p, p + 6, "bytes ")) return -1;
    p += 6;
    if (number(&p, end, &h->first) || p == end || *p++ != '-' ||
        number(&p, end, &h->last) || p == end || *p++ != '/' ||
        number(&p, end, &h->total) || p != end ||
        h->first > h->last || h->last >= h->total) return -1;
    h->range = 1;
    return 0;
}

static const char *end_of_line(const char *p, const char *end) {
    while (end - p >= 2) {
        if (p[0] == '\r' && p[1] == '\n') return p;
        ++p;
    }
    return NULL;
}

static int parse_headers(const char *p, const char *end, struct stream_headers *h) {
    const char *line = end_of_line(p, end);
    if (!line || line - p < 12 ||
        (http_strncmp(p, "HTTP/1.1 ", 9) && http_strncmp(p, "HTTP/1.0 ", 9)) ||
        p[9] < '1' || p[9] > '5' || p[10] < '0' || p[10] > '9' ||
        p[11] < '0' || p[11] > '9' || (line - p > 12 && p[12] != ' ') ||
        http_parse_status_line(p, &h->status) != 0) return -1;
    h->keepalive = p[7] == '1';
    p = line + 2;
    while ((line = end_of_line(p, end)) && line != p) {
        const char *name = p;
        while (p < line && *p != ':') {
            if ((unsigned char)*p <= 32u || (unsigned char)*p >= 127u) return -1;
            ++p;
        }
        if (p == name || p == line) return -1;
        const char *name_end = p++;
        while (p < line && (*p == ' ' || *p == '\t')) ++p;
        const char *value_end = line;
        while (value_end > p && (value_end[-1] == ' ' || value_end[-1] == '\t')) --value_end;
        if (same_field(name, name_end, "content-length")) {
            if (h->has_length || number(&p, value_end, &h->length) || p != value_end) return -1;
            h->has_length = 1;
        } else if (same_field(name, name_end, "content-range")) {
            /* A 416 response never authorizes an append. */
            if (h->status == 206 && parse_range(p, value_end, h)) return -1;
        } else if (same_field(name, name_end, "transfer-encoding")) {
            if (h->chunked || !same_field(p, value_end, "chunked")) return -1;
            h->chunked = 1;
        } else if (same_field(name, name_end, "content-encoding")) {
            if (h->encoding || !same_field(p, value_end, "identity")) return -1;
            h->encoding = 1;
        } else if (same_field(name, name_end, "connection")) {
            while (p < value_end) {
                const char *token = p;
                while (p < value_end && *p != ',') ++p;
                const char *trim = p;
                while (trim > token && (trim[-1] == ' ' || trim[-1] == '\t')) --trim;
                if (same_field(token, trim, "close")) h->close = 1;
                if (same_field(token, trim, "keep-alive")) h->keepalive = 1;
                if (p < value_end) ++p;
                while (p < value_end && (*p == ' ' || *p == '\t')) ++p;
            }
        } else if (same_field(name, name_end, "location")) {
            size_t size = (size_t)(value_end - p);
            if (!size || size >= sizeof(h->location) || h->location[0]) return -1;
            for (size_t i = 0; i < size; ++i) {
                if ((unsigned char)p[i] <= 32u || (unsigned char)p[i] >= 127u) return -1;
                h->location[i] = p[i];
            }
        }
        p = line + 2;
    }
    return line == p && !(h->has_length && h->chunked) ? 0 : -1;
}

static enum https_stream_event stream_finish(struct https_stream *s) {
    if ((s->bounded && s->remaining) || s->read_at != s->read_end) return HTTPS_STREAM_REJECTED;
    if (!s->keepalive) stream_drop_connection(s);
    s->state = STREAM_COMPLETE;
    return HTTPS_STREAM_DONE;
}

static enum https_stream_event stream_head(struct https_stream *s,
                                           struct https_stream_event_data *data) {
    const char *buffer = (const char *)s->buffer;
    const char *end = buffer + s->read_end;
    const char *headers_end = buffer;
    while (end - headers_end >= 4 && http_strncmp(headers_end, "\r\n\r\n", 4)) ++headers_end;
    if (end - headers_end < 4) {
        return s->read_end == sizeof(s->buffer) ? HTTPS_STREAM_REJECTED : HTTPS_STREAM_WAIT;
    }

    struct stream_headers h = {0};
    if (parse_headers(buffer, headers_end + 4, &h)) return HTTPS_STREAM_REJECTED;
    s->read_at = (size_t)(headers_end + 4 - buffer);
    if (http_status_is_redirect(h.status)) {
        if (++s->redirects > STREAM_REDIRECT_LIMIT || !h.location[0] ||
            http_resolve_location(&s->request, h.location, s->url, sizeof(s->url))) {
            return HTTPS_STREAM_REJECTED;
        }
        if (!h.keepalive || h.close || !h.has_length || h.length || s->read_at != s->read_end) {
            stream_drop_connection(s);
        }
        return stream_prepare_request(s) == 0 ? HTTPS_STREAM_PROGRESS : HTTPS_STREAM_REJECTED;
    }
    if (h.status == 206) {
        if (!s->offset || !h.range || h.first != s->offset || h.last != h.total - 1u ||
            (h.has_length && h.length != h.total - h.first)) return HTTPS_STREAM_REJECTED;
        data->offset = h.first;
        data->total = h.total;
    } else if (h.status == 200) {
        data->offset = 0;
        data->total = h.length;
    } else if (h.status == 416 && s->offset) {
        return HTTPS_STREAM_RESTART;
    } else {
        /* A published payload may briefly be absent on a CDN mirror. */
        return h.status == 404 || h.status == 408 || h.status == 429 ||
               h.status >= 500 ? HTTPS_STREAM_RETRY : HTTPS_STREAM_REJECTED;
    }
    s->bounded = h.has_length || h.status == 206;
    s->remaining = data->total - data->offset;
    s->chunked = h.chunked;
    s->chunk_left = 0;
    s->chunk_crlf = 0;
    s->keepalive = h.keepalive && !h.close && (h.has_length || h.chunked);
    s->state = STREAM_BODY;
    return HTTPS_STREAM_HEADERS;
}

static enum https_stream_event stream_body(struct https_stream *s,
                                           struct https_stream_event_data *data) {
    size_t available = s->read_end - s->read_at;
    const uint8_t *p = s->buffer + s->read_at;
    if (!s->chunked && s->bounded && !s->remaining) return stream_finish(s);
    if (!available) return HTTPS_STREAM_WAIT;
    if (s->chunked && !s->chunk_left) {
        if (s->chunk_crlf == 2) {
            const char *trailer = (const char *)p;
            const char *line = end_of_line(trailer, trailer + available);
            if (!line) return HTTPS_STREAM_WAIT;
            s->read_at += (size_t)(line - trailer) + 2u;
            return line == trailer ? stream_finish(s) : HTTPS_STREAM_PROGRESS;
        }
        if (s->chunk_crlf == 1) {
            if (available < 2u) return HTTPS_STREAM_WAIT;
            if (p[0] != '\r' || p[1] != '\n') return HTTPS_STREAM_REJECTED;
            s->read_at += 2u;
            s->chunk_crlf = 0;
            return HTTPS_STREAM_PROGRESS;
        }
        const char *line = end_of_line((const char *)p, (const char *)p + available);
        if (!line) return HTTPS_STREAM_WAIT;
        if (line == (const char *)p) return HTTPS_STREAM_REJECTED;
        size_t length = 0;
        while ((const char *)p < line && *p != ';') {
            int digit = http_hex_digit((char)*p++);
            if (digit < 0 || length > (HTTP_MAX_RESPONSE_SIZE - (unsigned)digit) / 16u) {
                return HTTPS_STREAM_REJECTED;
            }
            length = length * 16u + (unsigned)digit;
        }
        if (*p == ';' && p == s->buffer + s->read_at) return HTTPS_STREAM_REJECTED;
        s->read_at = (size_t)(line - (const char *)s->buffer) + 2u;
        s->chunk_left = length;
        if (!length) s->chunk_crlf = 2;
        return HTTPS_STREAM_PROGRESS;
    }
    size_t count = s->chunked && s->chunk_left < available ? s->chunk_left : available;
    if (s->bounded && count > s->remaining) return HTTPS_STREAM_REJECTED;
    data->data = p;
    data->length = count;
    s->read_at += count;
    if (s->bounded) s->remaining -= count;
    if (s->chunked) {
        s->chunk_left -= count;
        if (!s->chunk_left) s->chunk_crlf = 1;
    }
    return HTTPS_STREAM_DATA;
}

static enum https_stream_event stream_read(struct https_stream *s,
                                           struct https_stream_event_data *data) {
    enum https_stream_event event = s->state == STREAM_HEADERS ?
                                     stream_head(s, data) : stream_body(s, data);
    if (event != HTTPS_STREAM_WAIT) return event;
    if (s->read_at) {
        size_t remain = s->read_end - s->read_at;
        for (size_t i = 0; i < remain; ++i) s->buffer[i] = s->buffer[s->read_at + i];
        s->read_at = 0;
        s->read_end = remain;
    }
    if (s->read_end == sizeof(s->buffer)) return HTTPS_STREAM_REJECTED;
    int r = tls_recv_poll(s->tls, s->buffer + s->read_end, sizeof(s->buffer) - s->read_end);
    if (r == TLS_WOULD_BLOCK) return HTTPS_STREAM_WAIT;
    if (r < 0) return HTTPS_STREAM_RETRY;
    if (!r) {
        return s->state == STREAM_BODY && !s->bounded && !s->chunked ?
                   stream_finish(s) : HTTPS_STREAM_RETRY;
    }
    s->read_end += (size_t)r;
    return HTTPS_STREAM_PROGRESS;
}

enum https_stream_event https_stream_poll(struct https_stream *s,
                                         struct https_stream_event_data *data) {
    uint64_t now = x64_timebase_now_us();
    int result;
    enum https_stream_event event = HTTPS_STREAM_PROGRESS;
    http_memset(data, 0, sizeof(*data));
    if (now >= s->deadline) return HTTPS_STREAM_RETRY;
    switch (s->state) {
    case STREAM_OPEN:
        if (stream_open(s, now)) return HTTPS_STREAM_RETRY;
        break;
    case STREAM_CONNECT:
        result = socket_connect_poll(s->socket);
        if (result < 0) return HTTPS_STREAM_RETRY;
        if (!result) {
            if (now >= s->next_syn && s->syn_retries < 3u) {
                socket_connect_retransmit(s->socket);
                s->next_syn = now + (1000000u << ++s->syn_retries);
            }
            return HTTPS_STREAM_WAIT;
        }
        s->tls = tls_connect_start(s->socket, s->request.host, &s->config);
        if (!s->tls) return HTTPS_STREAM_RETRY;
        s->port = s->request.port;
        http_strcpy(s->origin, s->request.host, sizeof(s->origin));
        s->state = STREAM_HANDSHAKE;
        break;
    case STREAM_HANDSHAKE:
        result = tls_connect_poll(s->tls);
        if (result < 0) return HTTPS_STREAM_RETRY;
        if (!result) return HTTPS_STREAM_WAIT;
        s->state = STREAM_SEND;
        break;
    case STREAM_SEND:
        result = tls_send_poll(s->tls, s->request_bytes + s->sent, s->request_size - s->sent);
        if (result == TLS_WOULD_BLOCK) return HTTPS_STREAM_WAIT;
        if (result < 0) return HTTPS_STREAM_RETRY;
        s->sent += (size_t)result;
        if (s->sent == s->request_size) s->state = STREAM_HEADERS;
        break;
    case STREAM_HEADERS:
    case STREAM_BODY:
        event = stream_read(s, data);
        break;
    default:
        return HTTPS_STREAM_REJECTED;
    }
    if (event > HTTPS_STREAM_WAIT) s->deadline = x64_timebase_now_us() + STREAM_IDLE_US;
    return event;
}
