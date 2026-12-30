// SPDX-License-Identifier: Apache-2.0
// Gets small pictures from the camera and reports what it finds as ONVIF motion.
//
//     idf.py -DEXTRA_COMPONENT_DIRS=examples/frame_hook build flash monitor
//
// detect() is where a neural network would go. It runs in the tap task, at a priority below the video
// tasks and on the same core as them (1); a slow detector only gets fewer pictures.
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "onvif_events.h"
#include "video_pipeline.h"

static const char *TAG = "frame_hook";

// Stand-in for a detector: is the middle of the picture much brighter than the whole?
static bool detect(const camera_frame_t *f)
{
    uint32_t all = 0, middle = 0;
    for (int y = 0; y < f->height; y++) {
        const uint16_t *row = (const uint16_t *)(f->data + y * f->stride);
        for (int x = 0; x < f->width; x++) {
            const int green = row[x] >> 5 & 63;
            all += green;
            if (y > f->height / 3 && y < f->height * 2 / 3 && x > f->width / 3 && x < f->width * 2 / 3) middle += green;
        }
    }
    return middle * 9 > all * 3 / 2;
}

static void on_frame(const camera_frame_t *f, void *user_data)
{
    const int64_t t = esp_timer_get_time();
    const bool found = detect(f);
    if (found) onvif_event_trigger_motion(3000); // active for 3 s, extended by every further call
    ESP_LOGI(TAG, "picture %lu: %ux%u, %s, %lld us", (unsigned long)f->seq, f->width, f->height, found ? "found" : "nothing",
             esp_timer_get_time() - t);
}

void camera_app_start(void)
{
    const camera_tap_config_t cfg = {.max_width = 320, .max_height = 320, .format = CAMERA_FRAME_RGB565, .fps = 1};
    camera_tap_handle_t tap;
    ESP_ERROR_CHECK(video_pipeline_add_tap(&cfg, on_frame, NULL, &tap));
}
