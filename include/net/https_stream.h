#ifndef NET_HTTPS_STREAM_H
#define NET_HTTPS_STREAM_H

#include <stddef.h>
#include <stdint.h>

struct https_stream;
struct tls_config;

enum https_stream_event {
    HTTPS_STREAM_RESTART = -3, /* Resume was rejected. Retry from byte zero. */
    HTTPS_STREAM_REJECTED = -2,
    HTTPS_STREAM_RETRY = -1,
    HTTPS_STREAM_WAIT = 0,
    HTTPS_STREAM_PROGRESS,
    HTTPS_STREAM_HEADERS,
    HTTPS_STREAM_DATA,
    HTTPS_STREAM_DONE
};

struct https_stream_event_data {
    size_t offset; /* First byte of the representation returned by the server. */
    size_t total;  /* Full representation size, or zero if unknown. */
    const uint8_t *data;
    size_t length;
};

/* One context per cooperative download worker. DATA is valid until the next
 * call on that worker. Closing a request drops any unfinished connection. */
struct https_stream *https_stream_create(const struct tls_config *config);
void https_stream_destroy(struct https_stream *stream);
void https_stream_cancel(struct https_stream *stream);
int https_stream_start(struct https_stream *stream, const char *url, size_t offset);
enum https_stream_event https_stream_poll(struct https_stream *stream,
                                         struct https_stream_event_data *data);

#endif
