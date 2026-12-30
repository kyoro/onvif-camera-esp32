// SPDX-License-Identifier: Apache-2.0
// What the pipeline needs from a camera. camera_uvc is one implementation; a MIPI CSI source
// would provide the same table and deliver frames through the same sink.
#pragma once
#include "esp_err.h"
#include "frame_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { VIDEO_FORMAT_MJPEG, VIDEO_FORMAT_YUY2, VIDEO_FORMAT_H264, VIDEO_FORMAT_OTHER } video_format_t;

typedef struct {
    video_format_t format;
    uint16_t width, height;
    float fps_max, fps_min;
} video_mode_t;

typedef struct {
    uint16_t width, height;
    uint8_t fps;
} video_request_t;

typedef struct {
    // Called from the source's own task; must not block. Keep the frame with media_frame_ref().
    void (*on_frame)(media_frame_t *jpeg, void *ctx);
    // The source is about to free its buffers: drop every reference now.
    void (*on_flush)(void *ctx);
    void *ctx;
} video_sink_t;

typedef struct {
    bool connected, streaming;
    bool recovering; // we switched the port off and on, and no picture has come since
    char manufacturer[48], product[64];
    uint16_t vid, pid;
    video_mode_t mode; // current
    uint32_t frames, bad_frames, dropped_frames, transfer_errors, overflows, reconnects;
    size_t last_frame_bytes;
} video_source_status_t;

#ifdef __cplusplus
}
#endif
