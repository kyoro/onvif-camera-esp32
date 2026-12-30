// SPDX-License-Identifier: Apache-2.0
// USB webcam (UVC, MJPEG). Finds the camera by itself, picks the closest mode to the request,
// and recovers from unplugging and from cameras that stop sending.
#pragma once
#include "video_source.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CAMERA_UVC_MAX_MODES 48

esp_err_t camera_uvc_start(const video_request_t *request, const video_sink_t *sink);
// Reopens the stream with another mode.
void camera_uvc_set_request(const video_request_t *request);
void camera_uvc_get_status(video_source_status_t *out);
size_t camera_uvc_get_modes(video_mode_t *out, size_t max);
// Cuts and restores USB port power, as if the cable had been unplugged.
void camera_uvc_power_cycle(void);

typedef enum {
    CAMERA_CTRL_EXPOSURE_AUTO, // 0 = manual, 1 = automatic
    CAMERA_CTRL_EXPOSURE,      // 100 us units
    CAMERA_CTRL_GAIN,
    CAMERA_CTRL_BRIGHTNESS,
    CAMERA_CTRL_CONTRAST,
    CAMERA_CTRL_SATURATION,
    CAMERA_CTRL_SHARPNESS,
    CAMERA_CTRL_WHITE_BALANCE_AUTO,
    CAMERA_CTRL_WHITE_BALANCE, // kelvin
    CAMERA_CTRL_BACKLIGHT,
    CAMERA_CTRL_POWER_LINE,    // 0 off, 1 = 50 Hz, 2 = 60 Hz
    CAMERA_CTRL_COUNT,
} camera_ctrl_t;

typedef struct {
    const char *name;
    bool supported;
    int32_t value, min, max, step, def;
} camera_ctrl_info_t;

// ESP_ERR_NOT_SUPPORTED if this camera lacks the control, ESP_ERR_INVALID_STATE if unplugged.
esp_err_t camera_uvc_get_control(camera_ctrl_t ctrl, camera_ctrl_info_t *out);
esp_err_t camera_uvc_set_control(camera_ctrl_t ctrl, int32_t value);
const char *camera_uvc_control_name(camera_ctrl_t ctrl);

#ifdef __cplusplus
}
#endif
