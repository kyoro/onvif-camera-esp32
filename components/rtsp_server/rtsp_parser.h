// SPDX-License-Identifier: Apache-2.0
// Request parsing without ESP-IDF, tested on the host.
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char method[16], url[256], cseq[16], session[32], transport[256], user_agent[64], require[64];
    char authorization[640];
    size_t content_length;
} rtsp_request_t;

// Bytes used by the first request including its body, 0 if incomplete, -1 if malformed.
int rtsp_parse_request(const char *data, size_t len, rtsp_request_t *out);

typedef struct {
    bool tcp;
    int first, second; // channels or ports
} rtsp_transport_t;
// Picks the first usable option of a Transport header.
bool rtsp_parse_transport(const char *header, rtsp_transport_t *out);
