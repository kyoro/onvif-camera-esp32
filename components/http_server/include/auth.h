// SPDX-License-Identifier: Apache-2.0
// HTTP/RTSP Digest (RFC 2617/7616, MD5) and WS-Security UsernameToken. Parsing never allocates and
// is tested on the host.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUTH_REALM "onvif-camera"
#define AUTH_NONCE_SIZE 49

typedef enum { AUTH_OK, AUTH_DENIED, AUTH_STALE } auth_result_t;

// header: the value of Authorization. A NULL nonce skips the nonce comparison and returns the
// client's nonce in nonce_out for auth_nonce_check().
auth_result_t auth_digest_verify(const char *header, const char *method, const char *user, const char *password,
                                 const char *nonce, char *nonce_out, size_t nonce_out_size);
// Stateless nonces: a timestamp and a keyed hash of it.
void auth_nonce_make(const uint8_t key[16], uint32_t now_s, char out[AUTH_NONCE_SIZE]);
auth_result_t auth_nonce_check(const uint8_t key[16], uint32_t now_s, uint32_t max_age_s, const char *nonce);
// password_digest and nonce in base64, as in the token. created may be empty.
bool auth_wsse_verify(const char *password_digest, const char *nonce, const char *created, const char *password);
bool auth_equal(const char *a, const char *b); // constant time
// 2026-12-30T10:00:00Z, with optional fraction -> Unix time; 0 if malformed
int64_t auth_parse_utc(const char *s);

#ifdef __cplusplus
}
#endif
