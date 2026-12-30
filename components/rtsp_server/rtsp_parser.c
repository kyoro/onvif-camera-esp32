// SPDX-License-Identifier: Apache-2.0
#include "rtsp_parser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool copy(char *out, size_t size, const char *s, size_t n)
{
    if (n >= size) return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 0x20 || s[i] == 0x7F) return false; // would let a client inject headers
    memcpy(out, s, n);
    out[n] = 0;
    return true;
}

int rtsp_parse_request(const char *d, size_t len, rtsp_request_t *o)
{
    memset(o, 0, sizeof(*o));
    const char *end = NULL;
    for (size_t i = 0; i + 4 <= len; i++)
        if (!memcmp(d + i, "\r\n\r\n", 4)) {
            end = d + i + 2;
            break;
        }
    if (!end) return 0;
    const char *eol = memchr(d, '\r', len);
    const char *a = memchr(d, ' ', eol - d);
    if (!a) return -1;
    const char *b = memchr(a + 1, ' ', eol - a - 1);
    if (!b || eol - b < 6 || memcmp(b + 1, "RTSP/", 5) || !copy(o->method, sizeof(o->method), d, a - d) ||
        !copy(o->url, sizeof(o->url), a + 1, b - a - 1))
        return -1;
    strcpy(o->cseq, "0");
    static const struct { const char *name; size_t offset, size; } H[] = {
#define F(n, f) {n, offsetof(rtsp_request_t, f), sizeof(((rtsp_request_t *)0)->f)}
        F("CSeq", cseq), F("Session", session), F("Transport", transport), F("User-Agent", user_agent), F("Require", require),
        F("Authorization", authorization)};
    for (const char *p = eol + 2; p < end; p = eol + 2) {
        eol = p;
        while (eol < end && *eol != '\r') eol++;
        const char *colon = memchr(p, ':', eol - p);
        if (!colon) continue;
        const char *v = colon + 1, *ve = eol;
        while (v < ve && (*v == ' ' || *v == '\t')) v++;
        while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
        const size_t n = colon - p;
        if (n == 14 && !strncasecmp(p, "Content-Length", 14)) {
            char num[12];
            if (!copy(num, sizeof(num), v, ve - v)) return -1;
            o->content_length = strtoul(num, NULL, 10);
            if (o->content_length > 4096) return -1;
        }
        for (size_t i = 0; i < sizeof(H) / sizeof(H[0]); i++)
            if (strlen(H[i].name) == n && !strncasecmp(p, H[i].name, n) && !copy((char *)o + H[i].offset, H[i].size, v, ve - v)) {
                if (H[i].offset != offsetof(rtsp_request_t, user_agent)) return -1;
                o->user_agent[0] = 0; // unimportant
            }
    }
    char *semi = strchr(o->session, ';');
    if (semi) *semi = 0;
    const size_t total = (end + 2 - d) + o->content_length;
    return total <= len ? (int)total : 0;
}

bool rtsp_parse_transport(const char *h, rtsp_transport_t *o)
{
    while (*h) {
        while (*h == ' ' || *h == ',') h++;
        const char *end = strchr(h, ',');
        const size_t n = end ? (size_t)(end - h) : strlen(h);
        char t[128];
        if (n && n < sizeof(t)) {
            memcpy(t, h, n);
            t[n] = 0;
            const char *p;
            if (!strstr(t, "multicast")) {
                int a, b;
                if (!strncasecmp(t, "RTP/AVP/TCP", 11)) {
                    *o = (rtsp_transport_t){true, 0, 1};
                    if ((p = strstr(t, "interleaved="))) {
                        const int c = sscanf(p + 12, "%d-%d", &a, &b);
                        if (c >= 1) o->first = a, o->second = c == 2 ? b : a + 1;
                    }
                    if (o->first >= 0 && o->first < 256 && o->second >= 0 && o->second < 256) return true;
                } else if (!strncasecmp(t, "RTP/AVP", 7) && (!t[7] || t[7] == ';' || !strncasecmp(t + 7, "/UDP", 4)) &&
                           (p = strstr(t, "client_port="))) {
                    const int c = sscanf(p + 12, "%d-%d", &a, &b);
                    if (c == 1) b = a + 1;
                    if (c >= 1 && a > 0 && a < 65536 && b > 0 && b < 65536) {
                        *o = (rtsp_transport_t){false, a, b};
                        return true;
                    }
                }
            }
        }
        h += n;
    }
    return false;
}
