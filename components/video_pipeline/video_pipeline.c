// SPDX-License-Identifier: Apache-2.0
#include "video_memory.h"
#include "video_pipeline.h"

#include <string.h>

#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "video_encoder.h"

static const char *TAG = "pipeline";

#define RAW_BUFFERS 4   // decoding, waiting, encoding, tap
#define AU_BUFFERS 22 // the RTSP queue length, one being sent by each of 5 clients, one being written
#define MAX_SUBSCRIBERS 8
#define MAX_TAPS 3

struct video_subscriber {
    bool used;
    video_stream_t stream;
    video_au_callback_t cb;
    void *ctx;
};
struct camera_tap {
    bool used;
    camera_tap_config_t cfg;
    camera_frame_callback_t cb;
    void *ctx;
    int64_t next_us, started_us;
    uint8_t *buf;
    size_t buf_size;
};

static video_pipeline_config_t s_cfg;
static bool s_reconfigure;
static QueueHandle_t s_jpeg_q, s_raw_q, s_tap_q;
static SemaphoreHandle_t s_sub_lock, s_tap_lock;
static struct video_subscriber s_subs[MAX_SUBSCRIBERS];
static struct camera_tap s_taps[MAX_TAPS];
static atomic_int s_tap_count;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static media_frame_t *s_latest;
static atomic_bool s_want_idr[VIDEO_STREAM_COUNT];
static ppa_client_handle_t s_ppa_scale, s_ppa_tap;

// encoder task only
static h264_encoder_handle_t s_enc;
static int s_streams;
static frame_pool_handle_t s_raw_pool, s_sub_raw_pool;
static frame_pool_handle_t s_out_pool;                 // one buffer for the largest picture, filled by the encoder
static frame_pool_handle_t s_au_pool[VIDEO_STREAM_COUNT]; // copies of the real size, 17 KB on average
static uint16_t s_width, s_height;

typedef struct {
    uint32_t count, max;
    uint64_t sum;
} acc_t;
static struct {
    uint32_t camera, encoded, decode_errors, encode_errors, drop_dec, drop_enc, drop_out;
    uint64_t bytes, sub_bytes;
    uint32_t camera_w, encoded_w; // since the last reset
    int64_t since;
    acc_t decode, encode, scale, latency;
    bool running;
    uint16_t sub_w, sub_h;
} s_st;

static void acc(acc_t *a, int64_t since)
{
    const uint32_t us = esp_timer_get_time() - since;
    portENTER_CRITICAL(&s_mux);
    a->count++;
    a->sum += us;
    if (us > a->max) a->max = us;
    portEXIT_CRITICAL(&s_mux);
}

// Puts a frame into a one-place queue; returns true if an older one had to go.
static bool replace(QueueHandle_t q, media_frame_t *f)
{
    media_frame_t *old = NULL;
    const bool had = xQueueReceive(q, &old, 0) == pdPASS;
    if (had) media_frame_unref(old);
    media_frame_ref(f);
    if (xQueueSend(q, &f, 0) != pdPASS) media_frame_unref(f);
    return had;
}

static void drain(QueueHandle_t q)
{
    media_frame_t *f;
    while (xQueueReceive(q, &f, 0) == pdPASS) media_frame_unref(f);
}

static void set_latest(media_frame_t *f)
{
    if (f) media_frame_ref(f);
    portENTER_CRITICAL(&s_mux);
    media_frame_t *old = s_latest;
    s_latest = f;
    portEXIT_CRITICAL(&s_mux);
    media_frame_unref(old);
}

media_frame_t *video_pipeline_get_jpeg(void)
{
    portENTER_CRITICAL(&s_mux);
    media_frame_t *f = s_latest;
    if (f) media_frame_ref(f);
    portEXIT_CRITICAL(&s_mux);
    return f;
}

// ---- camera side ----

static void on_camera_frame(media_frame_t *jpeg, void *ctx)
{
    s_st.camera++;
    s_st.camera_w++;
    set_latest(jpeg);
    // Thin out to the wanted rate. The schedule advances by whole periods, so 30 -> 15 is exactly
    // every second frame despite jitter.
    static int64_t next;
    const int64_t period = 1000000 / (s_cfg.fps ? s_cfg.fps : 30);
    if (jpeg->pts_us < next - period / 4) return;
    next = jpeg->pts_us - next > 2 * period ? jpeg->pts_us + period : next + period;
    if (replace(s_jpeg_q, jpeg)) s_st.drop_dec++;
}

static void on_camera_flush(void *ctx)
{
    set_latest(NULL);
    drain(s_jpeg_q);
}

video_sink_t video_pipeline_sink(void) { return (video_sink_t){on_camera_frame, on_camera_flush, NULL}; }

// ---- decoder ----

static void publish(video_stream_t stream, media_frame_t *au)
{
    xSemaphoreTake(s_sub_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_SUBSCRIBERS; i++)
        if (s_subs[i].used && s_subs[i].stream == stream) s_subs[i].cb(au, s_subs[i].ctx);
    xSemaphoreGive(s_sub_lock);
}

static void free_buffers(void)
{
    // Nothing new is produced meanwhile, so this ends as soon as everybody has let go.
    publish(VIDEO_STREAM_MAIN, NULL);
    publish(VIDEO_STREAM_SUB, NULL);
    drain(s_raw_q);
    drain(s_tap_q);
    frame_pool_handle_t *pools[] = {&s_raw_pool, &s_sub_raw_pool, &s_out_pool, &s_au_pool[0], &s_au_pool[1]};
    for (int i = 0; i < 5; i++) {
        if (!*pools[i]) continue;
        while (frame_pool_available(*pools[i]) < frame_pool_count(*pools[i])) {
            vTaskDelay(pdMS_TO_TICKS(5));
            esp_task_wdt_reset();
        }
        frame_pool_delete(*pools[i]);
        *pools[i] = NULL;
    }
}

static SemaphoreHandle_t s_enc_lock; // held while encoding or rebuilding

// Called from the decoder task when the picture size or the settings change.
static esp_err_t rebuild(uint16_t w, uint16_t h)
{
    xSemaphoreTake(s_enc_lock, portMAX_DELAY);
    s_st.running = false;
    h264_encoder_delete(s_enc);
    s_enc = NULL;
    xSemaphoreGive(s_enc_lock);
    free_buffers();

    const video_pipeline_config_t c = s_cfg;
    esp_err_t err = ESP_ERR_NO_MEM;
    // Half of 720p is 640x360. There is no sub stream at 1080p: scaling one picture takes 31 ms, which
    // halves the frame rate of the main stream. VGA is small enough by itself.
    const int num = 8;
    const uint16_t sw = w * num / 16, sh = (h * num / 16) & ~1;
    const int streams = c.sub_enabled && w > 640 && w <= 1280 ? 2 : 1;
    // 4 Mbit/s averages 17 KB a picture; key frames of detailed scenes reach a few hundred KB.
    const size_t au = VIDEO_ALIGN16(w) * VIDEO_ALIGN16(h) / 6 / 1024 * 1024 + (w > 1280 ? 16 : 64) * 1024;
    s_raw_pool = frame_pool_create(RAW_BUFFERS, VIDEO_RAW_SIZE(w, h), VIDEO_BUFFER_ALIGN, VIDEO_CAP_PIPELINE);
    s_out_pool = frame_pool_create(1, au, VIDEO_BUFFER_ALIGN, VIDEO_CAP_PIPELINE);
    bool ok = s_raw_pool && s_out_pool;
    for (int i = 0; ok && i < streams; i++) ok = (s_au_pool[i] = frame_pool_create_sized(AU_BUFFERS, VIDEO_CAP_PIPELINE)) != NULL;
    if (ok && streams > 1) {
        s_sub_raw_pool = frame_pool_create(1, VIDEO_RAW_SIZE(sw, sh), VIDEO_BUFFER_ALIGN, VIDEO_CAP_PIPELINE);
        ok = s_sub_raw_pool;
    }
    if (ok) {
        const h264_encoder_config_t e[2] = {
            {w, h, c.fps, c.gop, c.bitrate, c.qp_min, c.qp_max},
            {sw, sh, c.fps, c.gop, c.sub_bitrate, c.qp_min, c.qp_max},
        };
        xSemaphoreTake(s_enc_lock, portMAX_DELAY);
        err = h264_encoder_new(e, streams, &s_enc);
        s_streams = streams;
        s_st.running = err == ESP_OK;
        xSemaphoreGive(s_enc_lock);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%ux%u: %s", w, h, esp_err_to_name(err));
        free_buffers();
        return err;
    }
    s_width = w;
    s_height = h;
    s_st.sub_w = streams > 1 ? sw : 0;
    s_st.sub_h = streams > 1 ? sh : 0;
    ESP_LOGI(TAG, "%ux%u, %u fps, %lu kbit/s, GOP %u%s; free internal %u KB, PSRAM %u KB, reserved for video %u + %u KB", w, h, c.fps, c.bitrate / 1000,
             c.gop, streams > 1 ? ", with sub stream" : "", heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024,
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024,
             heap_caps_get_free_size(VIDEO_CAP_ENCODER) / 1024, heap_caps_get_free_size(VIDEO_CAP_PIPELINE) / 1024);
    return ESP_OK;
}

static void decode_task(void *arg)
{
    jpeg_to_yuv_handle_t dec;
    ESP_ERROR_CHECK(jpeg_to_yuv_new(&dec));
    esp_task_wdt_add(NULL);
    int64_t retry_at = 0;
    for (;;) {
        media_frame_t *jpeg;
        esp_task_wdt_reset();
        if (xQueueReceive(s_jpeg_q, &jpeg, pdMS_TO_TICKS(1000)) != pdPASS) continue;
        if (s_reconfigure || !s_enc || jpeg->width != s_width || jpeg->height != s_height) {
            if (!s_enc && !s_reconfigure && esp_timer_get_time() < retry_at) {
                media_frame_unref(jpeg);
                continue;
            }
            s_reconfigure = false;
            if (rebuild(jpeg->width, jpeg->height) != ESP_OK) {
                retry_at = esp_timer_get_time() + 5000000;
                media_frame_unref(jpeg);
                continue;
            }
        }
        media_frame_t *raw = frame_pool_acquire(s_raw_pool);
        if (!raw) { // a tap is holding on to one and the encoder is late
            s_st.drop_enc++;
            media_frame_unref(jpeg);
            continue;
        }
        const int64_t t = esp_timer_get_time();
        const esp_err_t err = jpeg_to_yuv_decode(dec, jpeg, raw);
        media_frame_unref(jpeg);
        if (err == ESP_OK) {
            acc(&s_st.decode, t);
            if (replace(s_raw_q, raw)) s_st.drop_enc++;
            if (atomic_load(&s_tap_count)) replace(s_tap_q, raw);
        } else {
            s_st.decode_errors++;
        }
        media_frame_unref(raw);
    }
}

// ---- encoder ----

static esp_err_t scale_sub(const media_frame_t *raw, media_frame_t *out)
{
    const float k = (float)s_st.sub_w / raw->width;
    // Whole macroblock rows are scaled so the cropped edge holds picture, not old data.
    const uint32_t in_h = VIDEO_ALIGN16(raw->height);
    const ppa_srm_oper_config_t op = {
        .in = {.buffer = raw->data, .pic_w = raw->width, .pic_h = in_h, .block_w = raw->width, .block_h = in_h,
               .srm_cm = PPA_SRM_COLOR_MODE_YUV420, .yuv_range = PPA_COLOR_RANGE_FULL, .yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601},
        .out = {.buffer = out->data, .buffer_size = out->capacity, .pic_w = VIDEO_ALIGN16(s_st.sub_w),
                .pic_h = VIDEO_ALIGN16(s_st.sub_h), .srm_cm = PPA_SRM_COLOR_MODE_YUV420, .yuv_range = PPA_COLOR_RANGE_FULL,
                .yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601},
        .scale_x = k, .scale_y = k,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    out->width = s_st.sub_w;
    out->height = s_st.sub_h;
    out->pts_us = raw->pts_us;
    out->seq = raw->seq;
    return ppa_do_scale_rotate_mirror(s_ppa_scale, &op);
}

// An encoded picture must not get lost, because the next ones refer to it. So this makes sure
// beforehand that there is room for a copy, however large it becomes.
static bool room_for_output(void)
{
    for (int i = 0; i < s_streams; i++)
        if (!frame_pool_available(s_au_pool[i])) return false;
    media_frame_t *out = frame_pool_acquire(s_out_pool);
    const size_t need = out->capacity * s_streams;
    media_frame_unref(out);
    return heap_caps_get_largest_free_block(VIDEO_CAP_PIPELINE) >= need;
}

static bool encode_one(int stream, const media_frame_t *raw)
{
    media_frame_t *out = frame_pool_acquire(s_out_pool);
    const int64_t t = esp_timer_get_time();
    const esp_err_t err = h264_encoder_encode(s_enc, stream, raw, out);
    media_frame_t *au = NULL;
    if (err == ESP_OK) {
        if (stream == VIDEO_STREAM_MAIN) {
            acc(&s_st.encode, t);
            acc(&s_st.latency, raw->pts_us);
            s_st.encoded++;
            s_st.encoded_w++;
            s_st.bytes += out->len;
        } else {
            s_st.sub_bytes += out->len;
        }
        au = frame_pool_copy_nals(s_au_pool[stream], out);
        if (au) publish(stream, au);
        else s_st.drop_out++, atomic_store(&s_want_idr[stream], true);
    } else {
        s_st.encode_errors++;
        ESP_LOGW(TAG, "encode: %s", esp_err_to_name(err));
    }
    media_frame_unref(au);
    media_frame_unref(out);
    return err == ESP_OK;
}

static void encode_task(void *arg)
{
    esp_task_wdt_add(NULL);
    for (;;) {
        media_frame_t *raw;
        esp_task_wdt_reset();
        if (xQueueReceive(s_raw_q, &raw, pdMS_TO_TICKS(1000)) != pdPASS) continue;
        xSemaphoreTake(s_enc_lock, portMAX_DELAY);
        // With two streams the hardware insists on strict turns, so both need a free buffer first.
        if (s_enc && raw->width == s_width) {
            const bool dual = s_streams > 1;
            if (!room_for_output()) {
                s_st.drop_out++;
            } else {
                for (int i = 0; i < s_streams; i++)
                    if (atomic_exchange(&s_want_idr[i], false)) h264_encoder_request_idr(s_enc, dual ? 0 : i);
                const bool ok = encode_one(VIDEO_STREAM_MAIN, raw);
                if (dual && ok) {
                    media_frame_t *small = frame_pool_acquire(s_sub_raw_pool);
                    const int64_t t = esp_timer_get_time();
                    if (scale_sub(raw, small) != ESP_OK) s_st.encode_errors++;
                    acc(&s_st.scale, t);
                    encode_one(VIDEO_STREAM_SUB, small);
                    media_frame_unref(small);
                }
            }
        }
        xSemaphoreGive(s_enc_lock);
        media_frame_unref(raw);
    }
}

esp_err_t video_pipeline_subscribe(video_stream_t stream, video_au_callback_t cb, void *ctx, video_subscriber_handle_t *out)
{
    esp_err_t err = ESP_ERR_NO_MEM;
    xSemaphoreTake(s_sub_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_SUBSCRIBERS; i++) {
        if (s_subs[i].used) continue;
        s_subs[i] = (struct video_subscriber){true, stream, cb, ctx};
        *out = &s_subs[i];
        err = ESP_OK;
        break;
    }
    xSemaphoreGive(s_sub_lock);
    if (err == ESP_OK) video_pipeline_request_keyframe(stream);
    return err;
}

void video_pipeline_unsubscribe(video_subscriber_handle_t sub)
{
    xSemaphoreTake(s_sub_lock, portMAX_DELAY);
    sub->used = false;
    xSemaphoreGive(s_sub_lock);
}

void video_pipeline_request_keyframe(video_stream_t stream) { atomic_store(&s_want_idr[stream], true); }

// ---- taps ----

static bool tap_buffer(struct camera_tap *tap, size_t size)
{
    size = (size + VIDEO_BUFFER_ALIGN - 1) & ~(VIDEO_BUFFER_ALIGN - 1);
    if (size <= tap->buf_size) return true;
    heap_caps_free(tap->buf);
    tap->buf = heap_caps_aligned_calloc(VIDEO_BUFFER_ALIGN, 1, size, MALLOC_CAP_SPIRAM);
    tap->buf_size = tap->buf ? size : 0;
    return tap->buf;
}

static void deliver_tap(const struct camera_tap *tap, const media_frame_t *raw, uint16_t w, uint16_t h, int bpp)
{
    const camera_frame_t f = {.data = tap->buf, .width = w, .height = h, .stride = w * bpp, .format = tap->cfg.format,
                              .pts_us = raw->pts_us, .seq = raw->seq, .source_width = raw->width, .source_height = raw->height,
                              .cost_us = esp_timer_get_time() - tap->started_us};
    tap->cb(&f, tap->ctx);
}

// Grey pictures are made by the CPU from one of every k rows. The scaler would read the whole
// picture, which at 1080p keeps the encoder waiting for memory and costs it 5 ms.
static void run_grey_tap(struct camera_tap *tap, const media_frame_t *raw)
{
    int k = 2;
    while (raw->width / k > tap->cfg.max_width || raw->height / k > tap->cfg.max_height) k++;
    const uint16_t w = raw->width / k, h = raw->height / k;
    if (!tap_buffer(tap, (size_t)w * h)) return;
    const uint32_t scale = 65536 / k;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = raw->data + (y * k + k / 2) * (raw->width * 3 / 2); // chroma, luma, luma, ...
        uint8_t *out = tap->buf + y * w;
        for (int x = 0, px = 0; x < w; x++) {
            uint32_t sum = 0;
            for (int i = 0; i < k; i++, px++) sum += row[(px >> 1) * 3 + 1 + (px & 1)];
            out[x] = sum * scale >> 16;
        }
    }
    deliver_tap(tap, raw, w, h, 1);
}

static inline uint8_t clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

// RGB888 for detectors, also by the CPU: every output pixel is the average over its full width and up
// to four rows. That reads a third of a 1080p picture where the scaler would read all of it.
static void run_rgb_tap(struct camera_tap *tap, const media_frame_t *raw)
{
    uint32_t w = tap->cfg.max_width, h = w * raw->height / raw->width;
    if (h > tap->cfg.max_height) h = tap->cfg.max_height, w = h * raw->width / raw->height;
    if (w > raw->width / 2 || h > raw->height / 2) w = raw->width / 2, h = raw->height / 2;
    if (!tap_buffer(tap, w * h * 3)) return;
    const uint32_t pairs = raw->width / 2, stride = pairs * 3; // U Y Y in even rows, V Y Y in odd ones
    for (uint32_t y = 0; y < h; y++) {
        const uint32_t p0 = y * (raw->height / 2) / h, p1 = (y + 1) * (raw->height / 2) / h;
        const uint32_t second = p1 > p0 + 1 ? p0 + (p1 - p0) / 2 : p0;
        const uint8_t *a = raw->data + p0 * 2 * stride, *b = raw->data + second * 2 * stride;
        uint8_t *out = tap->buf + y * w * 3;
        for (uint32_t x = 0, i = 0; x < w; x++, out += 3) {
            const uint32_t end = (x + 1) * pairs / w * 3, n = end - i;
            uint32_t luma = 0, u = 0, v = 0;
            for (; i < end; i += 3) {
                const uint8_t *a1 = a + i, *b1 = b + i, *a2 = a1 + stride, *b2 = b1 + stride;
                u += a1[0] + b1[0];
                v += a2[0] + b2[0];
                luma += a1[1] + a1[2] + a2[1] + a2[2] + b1[1] + b1[2] + b2[1] + b2[2];
            }
            const uint32_t k = 65536 * 3 / n; // n / 3 pairs
            const int Y = (luma >> 3) * k >> 8, U = (int)((u >> 1) * k >> 8) - 32768, V = (int)((v >> 1) * k >> 8) - 32768;
            out[0] = clamp8((Y + (V * 359 >> 8)) >> 8); // full-range BT.601, 8 fractional bits
            out[1] = clamp8((Y - (U * 88 >> 8) - (V * 183 >> 8)) >> 8);
            out[2] = clamp8((Y + (U * 454 >> 8)) >> 8);
        }
    }
    deliver_tap(tap, raw, w, h, 3);
}

static void run_tap(struct camera_tap *tap, const media_frame_t *raw)
{
    if (tap->cfg.format == CAMERA_FRAME_RGB888) {
        run_rgb_tap(tap, raw);
        return;
    }
    if (tap->cfg.format == CAMERA_FRAME_GRAY8) {
        run_grey_tap(tap, raw);
        return;
    }
    static const struct { ppa_srm_color_mode_t mode; uint8_t bpp; } F[] = {
        [CAMERA_FRAME_RGB565] = {PPA_SRM_COLOR_MODE_RGB565, 2},
    };
    int k = 16; // sixteenths
    while (k > 1 && (raw->width * k / 16 > tap->cfg.max_width || raw->height * k / 16 > tap->cfg.max_height)) k--;
    const uint16_t w = raw->width * k / 16, h = raw->height * k / 16;
    const int bpp = F[tap->cfg.format].bpp;
    if (!tap_buffer(tap, (size_t)w * h * bpp)) return;
    const ppa_srm_oper_config_t op = {
        .in = {.buffer = raw->data, .pic_w = raw->width, .pic_h = VIDEO_ALIGN16(raw->height), .block_w = raw->width,
               .block_h = raw->height & ~1, .srm_cm = PPA_SRM_COLOR_MODE_YUV420, .yuv_range = PPA_COLOR_RANGE_FULL,
               .yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601},
        .out = {.buffer = tap->buf, .buffer_size = tap->buf_size, .pic_w = w, .pic_h = h, .srm_cm = F[tap->cfg.format].mode,
                .yuv_range = PPA_COLOR_RANGE_FULL, .yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601},
        .scale_x = k / 16.0f, .scale_y = k / 16.0f,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    if (ppa_do_scale_rotate_mirror(s_ppa_tap, &op) != ESP_OK) return;
    deliver_tap(tap, raw, w, h, bpp);
}

static void tap_task(void *arg)
{
    for (;;) {
        media_frame_t *raw;
        xQueueReceive(s_tap_q, &raw, portMAX_DELAY);
        xSemaphoreTake(s_tap_lock, portMAX_DELAY);
        for (int i = 0; i < MAX_TAPS; i++) {
            struct camera_tap *t = &s_taps[i];
            if (!t->used || raw->pts_us < t->next_us || (t->cfg.wanted && !t->cfg.wanted(t->ctx))) continue;
            t->started_us = esp_timer_get_time();
            t->next_us = raw->pts_us + (int64_t)(1e6f / t->cfg.fps) - 15000;
            run_tap(t, raw);
        }
        xSemaphoreGive(s_tap_lock);
        media_frame_unref(raw);
    }
}

esp_err_t video_pipeline_add_tap(const camera_tap_config_t *cfg, camera_frame_callback_t cb, void *user, camera_tap_handle_t *out)
{
    ESP_RETURN_ON_FALSE(cfg->fps > 0 && cfg->max_width && cfg->max_height && cb, ESP_ERR_INVALID_ARG, TAG, "tap");
    esp_err_t err = ESP_ERR_NO_MEM;
    xSemaphoreTake(s_tap_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_TAPS; i++) {
        if (s_taps[i].used) continue;
        s_taps[i] = (struct camera_tap){.used = true, .cfg = *cfg, .cb = cb, .ctx = user};
        atomic_fetch_add(&s_tap_count, 1);
        *out = &s_taps[i];
        err = ESP_OK;
        break;
    }
    xSemaphoreGive(s_tap_lock);
    return err;
}

void video_pipeline_remove_tap(camera_tap_handle_t tap)
{
    xSemaphoreTake(s_tap_lock, portMAX_DELAY);
    heap_caps_free(tap->buf);
    memset(tap, 0, sizeof(*tap));
    atomic_fetch_sub(&s_tap_count, 1);
    xSemaphoreGive(s_tap_lock);
}

// ---- control ----

esp_err_t video_pipeline_start(const video_pipeline_config_t *config)
{
    s_cfg = *config;
    s_st.since = esp_timer_get_time();
    s_jpeg_q = xQueueCreate(1, sizeof(media_frame_t *));
    s_raw_q = xQueueCreate(1, sizeof(media_frame_t *));
    s_tap_q = xQueueCreate(1, sizeof(media_frame_t *));
    s_sub_lock = xSemaphoreCreateMutex();
    s_tap_lock = xSemaphoreCreateMutex();
    s_enc_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_jpeg_q && s_raw_q && s_tap_q && s_sub_lock && s_tap_lock && s_enc_lock, ESP_ERR_NO_MEM, TAG, "no memory");
    const ppa_client_config_t ppa = {.oper_type = PPA_OPERATION_SRM};
    ESP_RETURN_ON_ERROR(ppa_register_client(&ppa, &s_ppa_scale), TAG, "ppa");
    ESP_RETURN_ON_ERROR(ppa_register_client(&ppa, &s_ppa_tap), TAG, "ppa");
    // The codecs do the work; these tasks mostly wait.
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(encode_task, "encode", 4096, NULL, 17, NULL, 1) == pdPASS &&
                        xTaskCreatePinnedToCore(decode_task, "decode", 4096, NULL, 16, NULL, 1) == pdPASS &&
                        xTaskCreatePinnedToCore(tap_task, "tap", 6144, NULL, 4, NULL, 1) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "tasks");
    return ESP_OK;
}

void video_pipeline_configure(const video_pipeline_config_t *c)
{
    const bool rebuild_needed = c->gop != s_cfg.gop || c->qp_min != s_cfg.qp_min || c->qp_max != s_cfg.qp_max ||
                                c->sub_enabled != s_cfg.sub_enabled || c->fps != s_cfg.fps;
    xSemaphoreTake(s_enc_lock, portMAX_DELAY);
    s_cfg = *c;
    if (s_enc && !rebuild_needed) {
        h264_encoder_set_rate(s_enc, 0, c->bitrate, c->fps);
        if (s_streams > 1) h264_encoder_set_rate(s_enc, 1, c->sub_bitrate, c->fps);
    }
    xSemaphoreGive(s_enc_lock);
    if (rebuild_needed) s_reconfigure = true;
}

static video_timing_t timing(acc_t *a, bool reset)
{
    portENTER_CRITICAL(&s_mux);
    const video_timing_t t = {a->count, a->count ? a->sum / a->count : 0, a->max};
    if (reset) *a = (acc_t){0};
    portEXIT_CRITICAL(&s_mux);
    return t;
}

void video_pipeline_get_stats(video_pipeline_stats_t *o, bool reset)
{
    const int64_t now = esp_timer_get_time();
    const float sec = (now - s_st.since) / 1e6f;
    *o = (video_pipeline_stats_t){
        .running = s_st.running, .width = s_width, .height = s_height, .sub_width = s_st.sub_w, .sub_height = s_st.sub_h,
        .camera_fps = s_st.camera_w / sec, .encoded_fps = s_st.encoded_w / sec,
        .bitrate_kbps = s_st.bytes * 8 / sec / 1000, .sub_bitrate_kbps = s_st.sub_bytes * 8 / sec / 1000,
        .encoded = s_st.encoded, .decode_errors = s_st.decode_errors, .encode_errors = s_st.encode_errors,
        .dropped_decoder = s_st.drop_dec, .dropped_encoder = s_st.drop_enc, .dropped_output = s_st.drop_out,
        .decode = timing(&s_st.decode, reset), .encode = timing(&s_st.encode, reset), .scale = timing(&s_st.scale, reset),
        .latency = timing(&s_st.latency, reset),
    };
    if (reset) {
        s_st.camera_w = s_st.encoded_w = 0;
        s_st.bytes = s_st.sub_bytes = 0;
        s_st.since = now;
    }
}
