// SPDX-License-Identifier: Apache-2.0
#include "auth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "auth_crypto.h"

static void hex(const uint8_t *in, size_t n, char *out)
{
    static const char D[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        *out++ = D[in[i] >> 4];
        *out++ = D[in[i] & 15];
    }
    *out = 0;
}

static void md5_join(char out[33], const char *const *parts, int n)
{
    uint8_t h[16];
    auth_md5_ctx_t c;
    auth_md5_start(&c);
    for (int i = 0; i < n; i++) {
        if (i) auth_md5_add(&c, ":", 1);
        auth_md5_add(&c, parts[i], strlen(parts[i]));
    }
    auth_md5_end(&c, h);
    hex(h, 16, out);
}

bool auth_equal(const char *a, const char *b)
{
    const size_t n = strlen(a), m = strlen(b);
    uint8_t d = n != m;
    for (size_t i = 0; i < n; i++) d |= a[i] ^ b[m ? i % m : 0];
    return d == 0;
}

// Finds key=value or key="value" in a comma-separated list.
static bool param(const char *p, const char *key, char *out, size_t size)
{
    const size_t klen = strlen(key);
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == '\t') p++;
        const char *k = p;
        while (*p && *p != '=' && *p != ',') p++;
        size_t n = p - k;
        while (n && k[n - 1] == ' ') n--;
        const bool match = n == klen && !strncasecmp(k, key, klen);
        size_t o = 0;
        if (*p == '=') {
            p++;
            while (*p == ' ') p++;
            const bool quoted = *p == '"';
            if (quoted) p++;
            while (*p && (quoted ? *p != '"' : *p != ',' && *p != ' ')) {
                if (quoted && *p == '\\' && p[1]) p++;
                if (match) {
                    if (o + 1 >= size) return false;
                    out[o++] = *p;
                }
                p++;
            }
            if (quoted && *p++ != '"') return false;
        }
        if (match) {
            out[o] = 0;
            return true;
        }
        while (*p && *p != ',') p++;
    }
    return false;
}

// uri may be absolute; the query is left out because some clients forget it, and none matters here.
static bool same_path(const char *uri, const char *target)
{
    const char *host = strstr(uri, "://");
    if (host) {
        uri = strchr(host + 3, '/');
        if (!uri) uri = "/";
    }
    const size_t n = strcspn(uri, "?");
    return n == strcspn(target, "?") && !memcmp(uri, target, n);
}

auth_result_t auth_digest_verify(const char *header, const char *method, const char *user, const char *password,
                                 const char *target, const char *nonce, char *nonce_out, size_t nonce_out_size)
{
    if (!header || strncasecmp(header, "Digest ", 7) || !password[0]) return AUTH_DENIED;
    header += 7;
    char u[64], realm[64], n[64], uri[256], response[33], qop[16] = "", nc[16], cnonce[128], algorithm[16];
    if (!param(header, "username", u, sizeof(u)) || !param(header, "realm", realm, sizeof(realm)) ||
        !param(header, "nonce", n, sizeof(n)) || !param(header, "uri", uri, sizeof(uri)) ||
        !param(header, "response", response, sizeof(response)))
        return AUTH_DENIED;
    if (param(header, "algorithm", algorithm, sizeof(algorithm)) && strcasecmp(algorithm, "MD5")) return AUTH_DENIED;
    if (strcmp(realm, AUTH_REALM) || !auth_equal(u, user)) return AUTH_DENIED;
    char ha1[33], ha2[33], expect[33];
    md5_join(ha1, (const char *[]){user, realm, password}, 3);
    md5_join(ha2, (const char *[]){method, uri}, 2);
    if (param(header, "qop", qop, sizeof(qop)) && qop[0]) {
        if (strcasecmp(qop, "auth") || !param(header, "nc", nc, sizeof(nc)) || !param(header, "cnonce", cnonce, sizeof(cnonce)))
            return AUTH_DENIED;
        md5_join(expect, (const char *[]){ha1, n, nc, cnonce, qop, ha2}, 6);
    } else {
        md5_join(expect, (const char *[]){ha1, n, ha2}, 3);
    }
    for (char *c = response; *c; c++)
        if (*c >= 'A' && *c <= 'F') *c += 32;
    if (!auth_equal(expect, response)) return AUTH_DENIED;
    if (target && !same_path(uri, target)) return AUTH_DENIED; // the header belongs to another request
    if (nonce_out) snprintf(nonce_out, nonce_out_size, "%s", n);
    return !nonce || auth_equal(nonce, n) ? AUTH_OK : AUTH_STALE;
}

static void nonce_mac(const uint8_t key[16], uint32_t ip, const char *time, char out[41])
{
    // The hash is keyed at both ends; forging one would only yield a valid nonce, not a login.
    uint8_t buf[16 + 8 + 4 + 16], h[20];
    memcpy(buf, key, 16);
    memcpy(buf + 16, time, 8);
    memcpy(buf + 24, &ip, 4);
    memcpy(buf + 28, key, 16);
    auth_sha1(buf, sizeof(buf), h);
    hex(h, 20, out);
}

void auth_nonce_make(const uint8_t key[16], uint32_t ip, uint32_t now, char out[AUTH_NONCE_SIZE])
{
    snprintf(out, AUTH_NONCE_SIZE, "%08lx", (unsigned long)now);
    nonce_mac(key, ip, out, out + 8);
}

auth_result_t auth_nonce_check(const uint8_t key[16], uint32_t ip, uint32_t now, uint32_t max_age, const char *nonce)
{
    if (strlen(nonce) != AUTH_NONCE_SIZE - 1) return AUTH_STALE;
    char mac[41], t[9];
    nonce_mac(key, ip, nonce, mac);
    if (!auth_equal(mac, nonce + 8)) return AUTH_STALE;
    memcpy(t, nonce, 8);
    t[8] = 0;
    return now - (uint32_t)strtoul(t, NULL, 16) <= max_age ? AUTH_OK : AUTH_STALE;
}

static int b64_decode(const char *in, uint8_t *out, size_t size)
{
    uint32_t v = 0;
    int bits = 0;
    size_t n = 0;
    for (; *in && *in != '='; in++) {
        const char c = *in;
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (d < 0) return -1;
        v = v << 6 | d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= size) return -1;
            out[n++] = v >> bits;
        }
    }
    return n;
}

bool auth_wsse_verify(const char *digest, const char *nonce, const char *created, const char *password,
                      uint8_t want[20])
{
    uint8_t got[24], buf[256];
    if (!password[0] || b64_decode(digest, got, sizeof(got)) != 20) return false;
    const int n = b64_decode(nonce, buf, 64);
    const size_t c = strlen(created), p = strlen(password);
    if (n < 0 || n + c + p > sizeof(buf)) return false;
    memcpy(buf + n, created, c);
    memcpy(buf + n + c, password, p);
    auth_sha1(buf, n + c + p, want);
    uint8_t d = 0;
    for (int i = 0; i < 20; i++) d |= want[i] ^ got[i];
    return d == 0;
}

int64_t auth_parse_utc(const char *s)
{
    int y, mo, d, h, mi, se, n = 0;
    if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &se, &n) != 6 || !n || mo < 1 || mo > 12 || d < 1 || d > 31 ||
        h < 0 || h > 23 || mi < 0 || mi > 59 || se < 0 || se > 60 || y < 1970)
        return 0;
    // days from civil
    y -= mo <= 2;
    const int64_t era = y / 400, yoe = y - era * 400, doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return days * 86400 + h * 3600 + mi * 60 + se;
}
