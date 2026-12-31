// SPDX-License-Identifier: Apache-2.0
// camera JPEG -> hardware decoder -> 4:2:0 -> hardware H.264 -> subscribers
//
// Each stage has its own task and holds at most one waiting picture. When a stage falls behind,
// the older picture is dropped before it costs any more work, so delay cannot build up.
#pragma once
#include "video_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { VIDEO_STREAM_MAIN, VIDEO_STREAM_SUB, VIDEO_STREAM_COUNT } video_stream_t;

typedef struct {
    uint8_t fps;           // upper limit; faster cameras are thinned out
    uint32_t bitrate;      // bit/s
    uint8_t gop;
    uint8_t qp_min, qp_max;
    bool sub_enabled;
    uint32_t sub_bitrate;
} video_pipeline_config_t;

typedef struct {
    uint32_t count, avg_us, max_us;
} video_timing_t;

typedef struct {
    bool running;
    uint16_t width, height, sub_width, sub_height;
    float camera_fps, encoded_fps, bitrate_kbps, sub_bitrate_kbps;
    uint32_t encoded, decode_errors, encode_errors;
    uint32_t dropped_decoder, dropped_encoder, dropped_output; // stage busy; no free output buffer
    video_timing_t decode, encode, scale, latency; // latency: JPEG arrival to H.264 ready
} video_pipeline_stats_t;

esp_err_t video_pipeline_start(const video_pipeline_config_t *config);
// Bit rate and frame rate apply at once, the rest rebuilds the encoder.
void video_pipeline_configure(const video_pipeline_config_t *config);
// Connects a camera: pass this to its start function.
video_sink_t video_pipeline_sink(void);
// Averages since the previous call with reset = true.
void video_pipeline_get_stats(video_pipeline_stats_t *out, bool reset);

// Encoded pictures. Runs in the encoder task: take a reference, queue it, return. Subscribing asks
// for a key frame. Unsubscribing waits until no callback is running. A NULL picture means that the
// encoder is being rebuilt and waits for all its pictures: give them back at once.
typedef void (*video_au_callback_t)(media_frame_t *au, void *ctx);
typedef struct video_subscriber *video_subscriber_handle_t;
esp_err_t video_pipeline_subscribe(video_stream_t stream, video_au_callback_t cb, void *ctx, video_subscriber_handle_t *out);
void video_pipeline_unsubscribe(video_subscriber_handle_t sub);
void video_pipeline_request_keyframe(video_stream_t stream);

// The newest camera JPEG, with a reference for the caller, or NULL. Release it quickly: it is one
// of the camera's own buffers.
media_frame_t *video_pipeline_get_jpeg(void);

// Small pictures for motion detection or AI. Runs in its own low-priority task; costs nothing
// while there is no tap. A slow callback only lowers its own rate. GRAY8 and RGB888 (bytes in
// this order, at most half the width) are made by the CPU. RGB565 uses the hardware scaler, which at
// 1080p takes memory bandwidth that the encoder needs.
typedef enum { CAMERA_FRAME_GRAY8, CAMERA_FRAME_RGB565, CAMERA_FRAME_RGB888 } camera_frame_format_t;
typedef struct {
    const uint8_t *data;
    uint16_t width, height;
    size_t stride;
    camera_frame_format_t format;
    int64_t pts_us;
    uint32_t seq;
    uint16_t source_width, source_height;
    uint32_t cost_us; // time spent making this picture
} camera_frame_t;
typedef void (*camera_frame_callback_t)(const camera_frame_t *frame, void *user_data);
typedef struct {
    uint16_t max_width, max_height; // the picture keeps its aspect ratio and fits inside
    camera_frame_format_t format;
    float fps;
    bool (*wanted)(void *user_data); // optional: asked before the work of making a picture
} camera_tap_config_t;
typedef struct camera_tap *camera_tap_handle_t;
esp_err_t video_pipeline_add_tap(const camera_tap_config_t *config, camera_frame_callback_t cb, void *user_data,
                                 camera_tap_handle_t *out);
void video_pipeline_remove_tap(camera_tap_handle_t tap);

#ifdef __cplusplus
}
#endif
