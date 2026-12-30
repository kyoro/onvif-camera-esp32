// SPDX-License-Identifier: Apache-2.0
// RTP packetizer for H.264 (RFC 6184, packetization-mode 1) and RTCP sender reports (RFC 3550).
// Emits header and payload separately, so the payload is sent straight from the encoder's buffer.
// Plain C, no ESP-IDF, tested on the host.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RTP_HEADER_SIZE 12
#define RTP_H264_MAX_HEADER (RTP_HEADER_SIZE + 2)
#define RTP_CLOCK_HZ 90000

typedef struct {
    uint32_t ssrc;
    uint16_t seq;
    uint8_t payload_type;
    uint32_t packets, octets; // for the sender report
    uint32_t last_rtp_time;
} rtp_h264_t;

// Return false to stop.
typedef bool (*rtp_emit_t)(void *ctx, const uint8_t *header, size_t header_len, const uint8_t *payload, size_t payload_len);

// Sends one NAL unit (without start code). last_nal sets the marker bit on the final packet of
// the access unit. max_packet counts everything from the RTP header on.
bool rtp_h264_send_nal(rtp_h264_t *rtp, const uint8_t *nal, size_t len, bool last_nal, uint32_t rtp_time,
                       size_t max_packet, rtp_emit_t emit, void *ctx);

// Sender report plus SDES CNAME. Returns the length.
size_t rtcp_write_sr(const rtp_h264_t *rtp, uint8_t *out, size_t size, uint32_t ntp_sec, uint32_t ntp_frac,
                     uint32_t rtp_time, const char *cname);
size_t rtcp_write_bye(const rtp_h264_t *rtp, uint8_t *out, size_t size);

#ifdef __cplusplus
}
#endif
