/*
 * userland/lib/capylibc-net/capy_net_http2_huffman.h
 *
 * P13b-2c (Etapa 16B): RFC 7541 Appendix B HPACK Huffman decoder.
 * Pure freestanding C11; static 256-node binary trie (zero heap).
 */
#ifndef CAPY_NET_HTTP2_HUFFMAN_H
#define CAPY_NET_HTTP2_HUFFMAN_H

#include <stddef.h>
#include <stdint.h>

/* Decode RFC 7541 Huffman-encoded bytes into NUL-terminated `out`.
 * Enforces RFC 7541 §5.2: rejects EOS inside payload, non-1 padding,
 * padding >= 8 bits, and CTL bytes (< 0x20 except '\t'). */
int capy_hpack_huffman_decode(const uint8_t *in, size_t in_len,
                              char *out, size_t out_cap, size_t *out_len);

/* Streaming-safe RFC 7541 Huffman decoder for oversized non-framing header
 * values (e.g. CSP/Link/Set-Cookie > out_cap): validates EVERY bit/EOS/CTL
 * byte across the entire input while storing only the prefix fitting in `out`
 * and setting `*out_truncated = 1` if truncated. Fails closed on bad padding,
 * EOS inside payload, or CTL bytes. */
int capy_hpack_huffman_decode_ex(const uint8_t *in, size_t in_len,
                                 char *out, size_t out_cap,
                                 size_t *out_len, size_t *out_full_len,
                                 int *out_truncated);

int capy_hpack_huffman_decode_trunc(const uint8_t *in, size_t in_len,
                                    char *out, size_t out_cap,
                                    size_t *out_len, int *out_truncated);

#endif /* CAPY_NET_HTTP2_HUFFMAN_H */
