// SPDX-License-Identifier: Apache-2.0
#include "rtp_h264.h"

#include <string.h>

static uint8_t *be16(uint8_t *p, uint16_t v)
{
    p[0] = v >> 8;
    p[1] = v;
    return p + 2;
}
static uint8_t *be32(uint8_t *p, uint32_t v) { return be16(be16(p, v >> 16), v); }

static bool send(rtp_h264_t *r, uint8_t *h, size_t hlen, const uint8_t *payload, size_t len, bool marker, uint32_t time,
                 rtp_emit_t emit, void *ctx)
{
    h[0] = 0x80;
    h[1] = (marker ? 0x80 : 0) | r->payload_type;
    be16(h + 2, r->seq++);
    be32(h + 4, time);
    be32(h + 8, r->ssrc);
    r->packets++;
    r->octets += hlen - RTP_HEADER_SIZE + len;
    r->last_rtp_time = time;
    return emit(ctx, h, hlen, payload, len);
}

bool rtp_h264_send_nal(rtp_h264_t *r, const uint8_t *nal, size_t len, bool last_nal, uint32_t time, size_t max_packet,
                       rtp_emit_t emit, void *ctx)
{
    if (!len || max_packet <= RTP_H264_MAX_HEADER)
        return false;
    uint8_t h[RTP_H264_MAX_HEADER];
    if (len <= max_packet - RTP_HEADER_SIZE)
        return send(r, h, RTP_HEADER_SIZE, nal, len, last_nal, time, emit, ctx);

    const size_t chunk = max_packet - RTP_H264_MAX_HEADER;
    const uint8_t type = nal[0] & 0x1F;
    h[12] = (nal[0] & 0xE0) | 28; // FU-A keeps F and NRI
    const uint8_t *p = nal + 1;   // the NAL header travels in the FU header
    size_t left = len - 1;
    for (bool first = true; left; first = false) {
        const size_t n = left < chunk ? left : chunk;
        const bool end = n == left;
        h[13] = (first ? 0x80 : 0) | (end ? 0x40 : 0) | type;
        if (!send(r, h, RTP_H264_MAX_HEADER, p, n, end && last_nal, time, emit, ctx))
            return false;
        p += n;
        left -= n;
    }
    return true;
}

size_t rtcp_write_sr(const rtp_h264_t *r, uint8_t *out, size_t size, uint32_t ntp_sec, uint32_t ntp_frac,
                     uint32_t rtp_time, const char *cname)
{
    size_t name = strlen(cname);
    if (name > 255) name = 255;
    // SDES chunk: ssrc, item header, name, then at least one zero up to a 32-bit boundary
    const size_t chunk = (4 + 2 + name + 1 + 3) & ~(size_t)3;
    const size_t total = 28 + 4 + chunk;
    if (size < total) return 0;
    memset(out, 0, total);
    uint8_t *p = out;
    *p++ = 0x80;
    *p++ = 200;
    p = be16(p, 6);
    p = be32(p, r->ssrc);
    p = be32(p, ntp_sec);
    p = be32(p, ntp_frac);
    p = be32(p, rtp_time);
    p = be32(p, r->packets);
    p = be32(p, r->octets);
    *p++ = 0x81;
    *p++ = 202;
    p = be16(p, chunk / 4);
    p = be32(p, r->ssrc);
    *p++ = 1; // CNAME
    *p++ = name;
    memcpy(p, cname, name);
    return total;
}

size_t rtcp_write_bye(const rtp_h264_t *r, uint8_t *out, size_t size)
{
    if (size < 8) return 0;
    out[0] = 0x81;
    out[1] = 203;
    be16(out + 2, 1);
    be32(out + 4, r->ssrc);
    return 8;
}
