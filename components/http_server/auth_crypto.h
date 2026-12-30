// SPDX-License-Identifier: Apache-2.0
// The hash functions auth.c needs. tests/host/mbedtls stands in for mbedTLS on the host.
#pragma once
#include "mbedtls/md5.h"
#include "mbedtls/sha1.h"

typedef mbedtls_md5_context auth_md5_ctx_t;
static inline void auth_md5_start(auth_md5_ctx_t *c)
{
    mbedtls_md5_init(c);
    mbedtls_md5_starts(c);
}
static inline void auth_md5_add(auth_md5_ctx_t *c, const void *d, size_t n) { mbedtls_md5_update(c, d, n); }
static inline void auth_md5_end(auth_md5_ctx_t *c, uint8_t out[16])
{
    mbedtls_md5_finish(c, out);
    mbedtls_md5_free(c);
}
static inline void auth_sha1(const void *d, size_t n, uint8_t out[20]) { mbedtls_sha1(d, n, out); }
