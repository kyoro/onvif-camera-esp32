// SPDX-License-Identifier: Apache-2.0
// Settings in NVS. One table describes every field, so the web API, storage and validation agree.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    // network
    char wifi_ssid[33], wifi_password[65];
    bool static_ip;
    char ip[16], netmask[16], gateway[16], dns[16];
    char ntp_server[64];
    // device
    char camera_name[33], username[33], password[65];
    // video
    int32_t width, height, fps, bitrate_kbps, gop, qp_min, qp_max;
    bool sub_stream;
    int32_t sub_bitrate_kbps;
    // motion detection
    bool motion_enabled;
    int32_t motion_sensitivity, motion_hold_ms;
} app_config_t;

typedef enum { // what a change affects
    APP_CONFIG_NETWORK = 1, // needs a restart
    APP_CONFIG_DEVICE = 2,
    APP_CONFIG_CAMERA = 4,
    APP_CONFIG_ENCODER = 8,
    APP_CONFIG_MOTION = 16,
} app_config_group_t;

typedef void (*app_config_listener_t)(uint32_t groups);

esp_err_t app_config_init(void); // also initializes NVS
app_config_t app_config_get(void);
// Applies the fields present in the object; all or nothing. error names the offending field.
esp_err_t app_config_update(const cJSON *changes, char *error, size_t error_size, uint32_t *changed_groups);
cJSON *app_config_to_json(void); // passwords become "" plus <name>_set
esp_err_t app_config_reset(void);
esp_err_t app_config_add_listener(app_config_listener_t listener);
// Stable over reboots and address changes: derived from the chip's factory MAC.
const char *app_config_uuid(void);
const char *app_config_serial(void);
const char *app_config_hostname(void);

#ifdef __cplusplus
}
#endif
