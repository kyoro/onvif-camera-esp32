// SPDX-License-Identifier: Apache-2.0
// Host stand-in for mbedTLS (RFC 1321). For the tests only.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    uint32_t s[4];
    uint64_t len;
    uint8_t buf[64];
} mbedtls_md5_context;

static inline void md5_block(mbedtls_md5_context *c, const uint8_t *p)
{
    static const uint8_t R[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    uint32_t a = c->s[0], b = c->s[1], d = c->s[3], e = c->s[2], w[16];
    for (int i = 0; i < 16; i++) w[i] = p[i * 4] | p[i * 4 + 1] << 8 | p[i * 4 + 2] << 16 | (uint32_t)p[i * 4 + 3] << 24;
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) f = (b & e) | (~b & d), g = i;
        else if (i < 32) f = (d & b) | (~d & e), g = (5 * i + 1) % 16;
        else if (i < 48) f = b ^ e ^ d, g = (3 * i + 5) % 16;
        else f = e ^ (b | ~d), g = (7 * i) % 16;
        f += a + (uint32_t)(int64_t)floor(fabs(sin(i + 1.0)) * 4294967296.0) + w[g];
        a = d;
        d = e;
        e = b;
        const int r = R[i / 16][i % 4];
        b += f << r | f >> (32 - r);
    }
    c->s[0] += a, c->s[1] += b, c->s[2] += e, c->s[3] += d;
}
static inline void mbedtls_md5_init(mbedtls_md5_context *c) { memset(c, 0, sizeof(*c)); }
static inline void mbedtls_md5_free(mbedtls_md5_context *c) { (void)c; }
static inline int mbedtls_md5_starts(mbedtls_md5_context *c)
{
    *c = (mbedtls_md5_context){.s = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476}};
    return 0;
}
static inline int mbedtls_md5_update(mbedtls_md5_context *c, const void *d, size_t n)
{
    for (const uint8_t *p = d; n--; p++) {
        c->buf[c->len++ % 64] = *p;
        if (c->len % 64 == 0) md5_block(c, c->buf);
    }
    return 0;
}
static inline int mbedtls_md5_finish(mbedtls_md5_context *c, uint8_t out[16])
{
    const uint64_t bits = c->len * 8;
    mbedtls_md5_update(c, "\x80", 1);
    while (c->len % 64 != 56) mbedtls_md5_update(c, "", 1);
    uint8_t l[8];
    for (int i = 0; i < 8; i++) l[i] = bits >> (8 * i);
    mbedtls_md5_update(c, l, 8);
    for (int i = 0; i < 16; i++) out[i] = c->s[i / 4] >> (8 * (i % 4));
    return 0;
}
