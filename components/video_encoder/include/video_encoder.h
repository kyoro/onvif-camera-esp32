// SPDX-License-Identifier: Apache-2.0
// The two hardware codecs of the ESP32-P4, wrapped so that a camera's JPEG becomes H.264 without
// a single CPU copy: the JPEG decoder's DMA writes 4:2:0 in exactly the layout the encoder reads.
#pragma once
#include "esp_err.h"
#include "frame_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIDEO_ALIGN16(x) (((x) + 15) & ~15)
#define VIDEO_RAW_SIZE(w, h) ((size_t)VIDEO_ALIGN16(w) * VIDEO_ALIGN16(h) * 3 / 2)
#define VIDEO_BUFFER_ALIGN 128 // PSRAM cache line; also satisfies both DMAs
#define VIDEO_MAX_PARAM_SET 64

typedef struct jpeg_to_yuv *jpeg_to_yuv_handle_t;
esp_err_t jpeg_to_yuv_new(jpeg_to_yuv_handle_t *out);
// out must come from a pool with VIDEO_RAW_SIZE buffers. Sets its size, pts and seq.
esp_err_t jpeg_to_yuv_decode(jpeg_to_yuv_handle_t dec, const media_frame_t *jpeg, media_frame_t *out);
void jpeg_to_yuv_delete(jpeg_to_yuv_handle_t dec);

typedef struct {
    uint16_t width, height;
    uint8_t fps, gop;
    uint32_t bitrate; // bit/s
    uint8_t qp_min, qp_max; // equal values give constant quality
} h264_encoder_config_t;

// Streams share one encoder; each has its own picture size and rate, but they share the GOP length.
typedef struct h264_encoder *h264_encoder_handle_t;
esp_err_t h264_encoder_new(const h264_encoder_config_t *streams, int count, h264_encoder_handle_t *out);
void h264_encoder_delete(h264_encoder_handle_t enc);
// Fills out->nals. ESP_ERR_INVALID_SIZE: the picture did not fit, the next one will be an IDR.
esp_err_t h264_encoder_encode(h264_encoder_handle_t enc, int stream, const media_frame_t *yuv, media_frame_t *out);
esp_err_t h264_encoder_set_rate(h264_encoder_handle_t enc, int stream, uint32_t bitrate, uint8_t fps);
void h264_encoder_request_idr(h264_encoder_handle_t enc, int stream);

#ifdef __cplusplus
}
#endif
