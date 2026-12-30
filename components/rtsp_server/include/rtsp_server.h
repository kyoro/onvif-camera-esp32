// SPDX-License-Identifier: Apache-2.0
// RTSP 1.0 server for the encoded streams: /stream/main and /stream/sub, over UDP or interleaved
// TCP, with digest authentication. Every client reads the same encoded pictures.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RTSP_PORT 554
#define RTSP_MAX_CLIENTS 5

typedef struct {
    uint32_t clients, playing;
    uint32_t sessions;       // since boot
    uint32_t sent_frames, skipped_frames; // skipped while waiting for a key frame after congestion
    uint64_t sent_bytes;
    uint32_t resyncs, auth_failures, udp_retries;
    uint32_t send_avg_us, send_max_us; // packetizing and handing one picture to the network stack
} rtsp_server_stats_t;

typedef struct {
    char ip[16], transport[8], stream[8], agent[48], state[8];
    uint32_t seconds, frames;
} rtsp_client_info_t;

esp_err_t rtsp_server_start(void);
void rtsp_server_get_stats(rtsp_server_stats_t *out, bool reset_timing);
int rtsp_server_get_clients(rtsp_client_info_t *out, int max);

#ifdef __cplusplus
}
#endif
