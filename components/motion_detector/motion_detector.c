// SPDX-License-Identifier: Apache-2.0
#include "motion_detector.h"

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "motion_algorithm.h"
#include "onvif_events.h"
#include "video_pipeline.h"

static const char *TAG = "motion";
static motion_detector_config_t s_cfg;
static motion_state_t *s_state;
static camera_tap_handle_t s_tap;
static motion_detector_stats_t s_stats;
static uint64_t s_cost;
static void (*volatile s_on_motion)(uint32_t);

static void on_picture(const camera_frame_t *f, void *arg)
{
    const int64_t t = esp_timer_get_time();
    const bool moving = motion_analyze(s_state, f->data, f->width, f->height, f->stride, s_cfg.sensitivity);
    s_cost += esp_timer_get_time() - t;
    s_stats.analyzed++;
    s_stats.level = s_state->level;
    if (!moving) return;
    s_stats.detections += !onvif_event_motion_active();
    onvif_event_trigger_motion(s_cfg.hold_ms);
    if (s_on_motion) s_on_motion(s_cfg.hold_ms);
}

void motion_detector_set_callback(void (*on_motion)(uint32_t)) { s_on_motion = on_motion; }

esp_err_t motion_detector_configure(const motion_detector_config_t *c)
{
    if (!s_state) s_state = heap_caps_calloc(1, sizeof(*s_state), MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(s_state, ESP_ERR_NO_MEM, TAG, "no memory");
    s_cfg = *c;
    s_stats.threshold = motion_threshold(c->sensitivity);
    if (c->enabled && !s_tap) {
        motion_reset(s_state);
        const camera_tap_config_t tap = {.max_width = 128, .max_height = 96, .format = CAMERA_FRAME_GRAY8, .fps = 5};
        ESP_RETURN_ON_ERROR(video_pipeline_add_tap(&tap, on_picture, NULL, &s_tap), TAG, "tap");
    } else if (!c->enabled && s_tap) {
        video_pipeline_remove_tap(s_tap);
        s_tap = NULL;
        s_stats.level = 0;
    }
    return ESP_OK;
}

void motion_detector_get_stats(motion_detector_stats_t *o)
{
    *o = s_stats;
    o->running = s_tap != NULL;
    o->cost_us = s_stats.analyzed ? s_cost / s_stats.analyzed : 0;
}
