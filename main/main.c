// SPDX-License-Identifier: Apache-2.0
// Puts the parts together and passes setting changes on to them.
#include "app_config.h"
#include "camera_uvc.h"
#include "console.h"
#include "diagnostics.h"
#include "esp_log.h"
#include "http_server.h"
#include "motion_detector.h"
#include "network_manager.h"
#include "onvif_discovery.h"
#include "onvif_events.h"
#include "onvif_server.h"
#include "rtsp_server.h"
#include "video_memory.h"
#include "video_pipeline.h"
#include "web_config.h"

static video_pipeline_config_t pipeline_config(const app_config_t *c)
{
    return (video_pipeline_config_t){.fps = c->fps, .bitrate = c->bitrate_kbps * 1000, .gop = c->gop, .qp_min = c->qp_min, .qp_max = c->qp_max,
                                     .sub_enabled = c->sub_stream, .sub_bitrate = c->sub_bitrate_kbps * 1000};
}
static video_request_t camera_request(const app_config_t *c) { return (video_request_t){c->width, c->height, c->fps}; }
static motion_detector_config_t motion_config(const app_config_t *c)
{
    return (motion_detector_config_t){c->motion_enabled, c->motion_sensitivity, c->motion_hold_ms};
}

static void on_config(uint32_t groups)
{
    const app_config_t c = app_config_get();
    if (groups & APP_CONFIG_ENCODER) {
        const video_pipeline_config_t p = pipeline_config(&c);
        video_pipeline_configure(&p);
    }
    if (groups & APP_CONFIG_CAMERA) {
        const video_request_t r = camera_request(&c);
        camera_uvc_set_request(&r);
    }
    if (groups & APP_CONFIG_MOTION) {
        const motion_detector_config_t m = motion_config(&c);
        motion_detector_configure(&m);
    }
}

// Called last. A component of your own can replace it to use the pictures and events: see examples/.
__attribute__((weak)) void camera_app_start(void) {}

void app_main(void)
{
    ESP_ERROR_CHECK(video_memory_init());
    ESP_ERROR_CHECK(app_config_init());
    const app_config_t c = app_config_get();
    if (!c.password[0]) ESP_LOGW("main", "no camera password yet: open the web page to set one");

    const video_pipeline_config_t p = pipeline_config(&c);
    const video_request_t r = camera_request(&c);
    const motion_detector_config_t m = motion_config(&c);
    ESP_ERROR_CHECK(video_pipeline_start(&p));
    const video_sink_t sink = video_pipeline_sink();
    ESP_ERROR_CHECK(camera_uvc_start(&r, &sink));

    ESP_ERROR_CHECK(onvif_events_init());
    ESP_ERROR_CHECK(network_manager_start());
    ESP_ERROR_CHECK(rtsp_server_start());
    ESP_ERROR_CHECK(http_server_start());
    ESP_ERROR_CHECK(onvif_server_start(camera_uvc_get_modes));
    ESP_ERROR_CHECK(web_config_start());
    ESP_ERROR_CHECK(onvif_discovery_start(onvif_server_scopes));

    ESP_ERROR_CHECK(motion_detector_configure(&m));
    ESP_ERROR_CHECK(app_config_add_listener(on_config));
    ESP_ERROR_CHECK(diagnostics_start());
    ESP_ERROR_CHECK(console_start());
    camera_app_start();
}
