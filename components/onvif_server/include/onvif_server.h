// SPDX-License-Identifier: Apache-2.0
// ONVIF device, media and event services over SOAP on the shared HTTP server.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "video_source.h"

#ifdef __cplusplus
extern "C" {
#endif

// get_modes lists what the camera offers, for the encoder options.
esp_err_t onvif_server_start(size_t (*get_modes)(video_mode_t *out, size_t max));
// Scope URIs, separated by spaces, as announced by discovery and GetScopes.
void onvif_server_scopes(char *out, size_t size);

// Which client calls what: tells how a video recorder uses the camera.
typedef struct {
    char operation[48], ip[16];
    uint32_t count, faults;
} onvif_call_t;
int onvif_server_get_calls(onvif_call_t *out, int max);

#ifdef __cplusplus
}
#endif
