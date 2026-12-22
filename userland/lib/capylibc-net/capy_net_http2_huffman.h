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

#endif /* CAPY_NET_HTTP2_HUFFMAN_H */
