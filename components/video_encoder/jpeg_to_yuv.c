// SPDX-License-Identifier: Apache-2.0
#include "driver/jpeg_decode.h"
#include "esp_check.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "video_encoder.h"

#if CONFIG_ESP_REV_MIN_FULL < 300
#error "Needs ESP32-P4 rev 3.0 or later: older chips cannot turn 4:2:2 JPEG into 4:2:0 while decoding."
#endif

static const char *TAG = "jpeg";

struct jpeg_to_yuv {
    jpeg_decoder_handle_t engine;
};

esp_err_t jpeg_to_yuv_new(jpeg_to_yuv_handle_t *out)
{
    struct jpeg_to_yuv *d = calloc(1, sizeof(*d));
    ESP_RETURN_ON_FALSE(d, ESP_ERR_NO_MEM, TAG, "no memory");
    const jpeg_decode_engine_cfg_t cfg = {.timeout_ms = 100};
    const esp_err_t err = jpeg_new_decoder_engine(&cfg, &d->engine);
    if (err != ESP_OK) {
        free(d);
        return err;
    }
    // Damaged frames are normal on USB and are counted by the pipeline.
    esp_log_level_set("jpeg.decoder", ESP_LOG_NONE);
    *out = d;
    return ESP_OK;
}

esp_err_t jpeg_to_yuv_decode(jpeg_to_yuv_handle_t d, const media_frame_t *jpeg, media_frame_t *out)
{
    jpeg_decode_picture_info_t info;
    ESP_RETURN_ON_ERROR(jpeg_decoder_get_info(jpeg->data, jpeg->len, &info), TAG, "bad header");
    if (info.width % 16 || VIDEO_RAW_SIZE(info.width, info.height) > out->capacity)
        return ESP_ERR_INVALID_SIZE;
    const jpeg_decode_cfg_t cfg = {.output_format = JPEG_DECODE_OUT_FORMAT_YUV420, .conv_std = JPEG_YUV_RGB_CONV_STD_BT601};
    uint32_t size = 0;
    const esp_err_t err = jpeg_decoder_process(d->engine, &cfg, jpeg->data, jpeg->len, out->data, out->capacity, &size);
    if (err != ESP_OK)
        return err;
    out->len = size;
    out->width = info.width;
    out->height = info.height;
    out->pts_us = jpeg->pts_us;
    out->seq = jpeg->seq;
    return ESP_OK;
}

void jpeg_to_yuv_delete(jpeg_to_yuv_handle_t d)
{
    if (d) {
        jpeg_del_decoder_engine(d->engine);
        free(d);
    }
}
