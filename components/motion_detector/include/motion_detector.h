// SPDX-License-Identifier: Apache-2.0
// Built-in motion detection on small grey pictures. Any other detector can replace it by calling
// onvif_event_set_motion() or onvif_event_trigger_motion() itself.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool enabled;
    uint8_t sensitivity; // 1..100
    uint32_t hold_ms;    // motion lasts this long after the last change
} motion_detector_config_t;

typedef struct {
    bool running;
    uint32_t analyzed, detections;
    float level;      // share of the picture that changed, in percent
    float threshold;  // level that counts as motion
    uint32_t cost_us; // average time per picture
} motion_detector_stats_t;

esp_err_t motion_detector_configure(const motion_detector_config_t *config); // starts and stops as needed
// Also called for every picture with motion, for example to switch an output. Must not block.
void motion_detector_set_callback(void (*on_motion)(uint32_t hold_ms));
void motion_detector_get_stats(motion_detector_stats_t *out);

#ifdef __cplusplus
}
#endif
