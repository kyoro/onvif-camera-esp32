// SPDX-License-Identifier: Apache-2.0
// Host stand-in for mbedTLS (RFC 3174). For the tests only.
#pragma once
#include <stdint.h>
#include <string.h>

static inline int mbedtls_sha1(const uint8_t *in, size_t n, uint8_t out[20])
{
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    const size_t total = (n + 8) / 64 * 64 + 64;
    for (size_t off = 0; off < total; off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++) {
            w[i] = 0;
            for (int j = 0; j < 4; j++) {
                const size_t k = off + i * 4 + j;
                const uint8_t b = k < n ? in[k] : k == n ? 0x80 : k >= total - 8 ? (uint8_t)((uint64_t)n * 8 >> (8 * (total - 1 - k))) : 0;
                w[i] = w[i] << 8 | b;
            }
        }
        for (int i = 16; i < 80; i++) {
            const uint32_t x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
            w[i] = x << 1 | x >> 31;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            const uint32_t f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
            static const uint32_t K[] = {0x5A827999, 0x6ED9EBA1, 0x8F1BBCDC, 0xCA62C1D6};
            const uint32_t t = (a << 5 | a >> 27) + f + e + K[i / 20] + w[i];
            e = d, d = c, c = b << 30 | b >> 2, b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    for (int i = 0; i < 20; i++) out[i] = h[i / 4] >> (24 - 8 * (i % 4));
    return 0;
}
