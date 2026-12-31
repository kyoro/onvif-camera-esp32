// SPDX-License-Identifier: Apache-2.0
#include "camera_uvc.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/usb_host.h"
#include "usb/uvc_host.h"
#include "video_memory.h"

static const char *TAG = "camera";

#define FRAME_BUFFERS 5
#define STALL_TIMEOUT_MS 5000
#define RECOVERY_TIMEOUT_MS 30000
#define EV_CONNECTED BIT0
#define EV_GONE BIT1
#define EV_REOPEN BIT2

typedef struct {
    media_frame_t frame;
    uvc_host_frame_t *uvc;
    atomic_bool busy;
} slot_t;

static video_sink_t s_sink;
static video_request_t s_request;
static EventGroupHandle_t s_events;
static SemaphoreHandle_t s_lock; // s_stream (controls), s_modes, s_status strings
static uvc_host_stream_hdl_t s_stream;
static slot_t s_slots[FRAME_BUFFERS];
static atomic_int s_outstanding;
static atomic_bool s_accept;
static uint8_t s_addr;
static uvc_host_frame_info_t *s_infos;
static size_t s_info_count;
static video_source_status_t s_status;
static int64_t s_last_frame_us;

static video_format_t to_format(enum uvc_host_stream_format f)
{
    switch (f) {
    case UVC_VS_FORMAT_MJPEG: return VIDEO_FORMAT_MJPEG;
    case UVC_VS_FORMAT_YUY2: return VIDEO_FORMAT_YUY2;
    case UVC_VS_FORMAT_H264: return VIDEO_FORMAT_H264;
    default: return VIDEO_FORMAT_OTHER;
    }
}

static void fps_range(const uvc_host_frame_info_t *f, float *lo, float *hi)
{
    uint32_t shortest = f->default_interval, longest = f->default_interval;
    if (f->interval_type == 0) {
        if (f->interval_min) shortest = f->interval_min;
        if (f->interval_max) longest = f->interval_max;
    } else {
        for (int i = 0; i < f->interval_type && i < CONFIG_UVC_INTERVAL_ARRAY_SIZE; i++) {
            if (!f->interval[i]) continue;
            if (f->interval[i] < shortest) shortest = f->interval[i];
            if (f->interval[i] > longest) longest = f->interval[i];
        }
    }
    *hi = shortest ? 1e7f / shortest : 0;
    *lo = longest ? 1e7f / longest : 0;
}

// The slowest rate the camera offers that is still at least the wanted one, else its fastest.
static float pick_fps(const uvc_host_frame_info_t *f, float want)
{
    float lo, hi;
    fps_range(f, &lo, &hi);
    if (f->interval_type == 0)
        return want < lo ? lo : want > hi ? hi : want;
    float best = 0;
    for (int i = 0; i < f->interval_type && i < CONFIG_UVC_INTERVAL_ARRAY_SIZE; i++) {
        if (!f->interval[i]) continue;
        const float fps = 1e7f / f->interval[i];
        if (fps >= want - 0.5f && (best == 0 || fps < best)) best = fps;
    }
    return best ? best : hi;
}

static bool pick_mode(const video_request_t *want, uvc_host_stream_format_t *out)
{
    const uvc_host_frame_info_t *best = NULL;
    float best_score = 0;
    for (size_t i = 0; i < s_info_count; i++) {
        const uvc_host_frame_info_t *f = &s_infos[i];
        // Limits of the hardware JPEG decoder and H.264 encoder.
        if (f->format != UVC_VS_FORMAT_MJPEG || f->h_res % 16 || f->v_res % 2 || f->h_res > 1920 || f->v_res > 1088 ||
            f->h_res < 80 || f->v_res < 80)
            continue;
        float lo, hi;
        fps_range(f, &lo, &hi);
        float score = fabsf((float)f->h_res - want->width) + fabsf((float)f->v_res - want->height);
        if (hi < want->fps - 0.5f) score += (want->fps - hi) * 20;
        if (!best || score < best_score) {
            best = f;
            best_score = score;
        }
    }
    if (!best)
        return false;
    *out = (uvc_host_stream_format_t){best->h_res, best->v_res, pick_fps(best, want->fps), UVC_VS_FORMAT_MJPEG};
    return true;
}

static void release_slot(media_frame_t *f)
{
    slot_t *s = f->owner;
    uvc_host_frame_t *uvc = s->uvc;
    atomic_store(&s->busy, false);
    uvc_host_frame_return(s_stream, uvc);
    atomic_fetch_sub(&s_outstanding, 1);
}

// Returns true if the pipeline keeps the frame until release_slot().
static bool deliver(const uvc_host_frame_t *f)
{
    const int64_t now = s_last_frame_us;
    size_t n = f->data_len;
    const uint8_t *p = f->data;
    // Cameras pad the end of a frame with zeros; the end marker must still be there.
    if (n > 1000 && p[0] == 0xFF && p[1] == 0xD8)
        while (n > 1000 && !(p[n - 2] == 0xFF && p[n - 1] == 0xD9) && f->data_len - n < 1024)
            n--;
    if (n <= 1000 || p[0] != 0xFF || p[1] != 0xD8 || p[n - 2] != 0xFF || p[n - 1] != 0xD9) {
        s_status.bad_frames++;
        return false;
    }
    s_status.frames++;
    s_status.last_frame_bytes = n;
    for (int i = 0; i < FRAME_BUFFERS; i++) {
        slot_t *s = &s_slots[i];
        if (atomic_exchange(&s->busy, true))
            continue;
        s->uvc = (uvc_host_frame_t *)f;
        s->frame = (media_frame_t){
            .data = f->data, .capacity = f->data_buffer_len, .len = n, .pts_us = now, .seq = s_status.frames,
            .width = s_status.mode.width, .height = s_status.mode.height, .keyframe = true, .release = release_slot,
            .owner = s};
        atomic_init(&s->frame.refs, 1);
        s_sink.on_frame(&s->frame, s_sink.ctx);
        media_frame_unref(&s->frame);
        return true;
    }
    return false;
}

static bool on_frame(const uvc_host_frame_t *f, void *ctx)
{
    s_last_frame_us = esp_timer_get_time();
    atomic_fetch_add(&s_outstanding, 1); // before s_accept: close_stream() goes the other way round
    const bool kept = atomic_load(&s_accept) && deliver(f);
    if (!kept) atomic_fetch_sub(&s_outstanding, 1);
    return !kept; // true: the driver may use the buffer again
}

static void on_stream_event(const uvc_host_stream_event_data_t *e, void *ctx)
{
    switch (e->type) {
    case UVC_HOST_DEVICE_DISCONNECTED:
        xEventGroupSetBits(s_events, EV_GONE);
        break;
    case UVC_HOST_TRANSFER_ERROR: s_status.transfer_errors++; break;
    case UVC_HOST_FRAME_BUFFER_OVERFLOW: s_status.overflows++; break;
    case UVC_HOST_FRAME_BUFFER_UNDERFLOW: s_status.dropped_frames++; break;
    default: break;
    }
}

static void on_driver_event(const uvc_host_driver_event_data_t *e, void *ctx)
{
    if (e->type != UVC_HOST_DRIVER_EVENT_DEVICE_CONNECTED || e->device_connected.uvc_stream_index != 0)
        return;
    size_t n = e->device_connected.frame_info_num;
    uvc_host_frame_info_t *list = heap_caps_calloc(n ? n : 1, sizeof(*list), MALLOC_CAP_SPIRAM);
    if (!list)
        return;
    if (uvc_host_get_frame_list(e->device_connected.dev_addr, 0, (uvc_host_frame_info_t(*)[])list, &n) != ESP_OK) {
        free(list);
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    free(s_infos);
    s_infos = list;
    s_info_count = n;
    s_addr = e->device_connected.dev_addr;
    xSemaphoreGive(s_lock);
    for (size_t i = 0; i < n; i++) {
        float lo, hi;
        fps_range(&list[i], &lo, &hi);
        ESP_LOGI(TAG, "mode: format %d %ux%u %.0f-%.0f fps", list[i].format, list[i].h_res, list[i].v_res, lo, hi);
    }
    xEventGroupSetBits(s_events, EV_CONNECTED);
}

static void copy_usb_string(char *out, size_t size, const usb_str_desc_t *d)
{
    size_t n = 0;
    if (d)
        for (int i = 0; i < (d->bLength - 2) / 2 && n + 1 < size; i++)
            out[n++] = d->wData[i] >= 0x20 && d->wData[i] < 0x7F ? d->wData[i] : '?';
    while (n && out[n - 1] == ' ')
        n--;
    out[n] = 0;
}

static void noop(const usb_host_client_event_msg_t *m, void *a) {}

static void read_identity(void)
{
    // The host library caches the strings, so a short-lived client is enough.
    usb_host_client_handle_t client;
    const usb_host_client_config_t c = {.max_num_event_msg = 5, .async = {.client_event_callback = noop}};
    if (usb_host_client_register(&c, &client) != ESP_OK)
        return;
    usb_device_handle_t dev;
    if (usb_host_device_open(client, s_addr, &dev) == ESP_OK) {
        const usb_device_desc_t *d;
        usb_device_info_t info;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (usb_host_get_device_descriptor(dev, &d) == ESP_OK) {
            s_status.vid = d->idVendor;
            s_status.pid = d->idProduct;
        }
        if (usb_host_device_info(dev, &info) == ESP_OK) {
            copy_usb_string(s_status.manufacturer, sizeof(s_status.manufacturer), info.str_desc_manufacturer);
            copy_usb_string(s_status.product, sizeof(s_status.product), info.str_desc_product);
        }
        xSemaphoreGive(s_lock);
        usb_host_device_close(client, dev);
    }
    usb_host_client_deregister(client);
}

static void close_stream(void)
{
    atomic_store(&s_accept, false);
    s_status.streaming = false;
    s_sink.on_flush(s_sink.ctx);
    for (int i = 0; atomic_load(&s_outstanding) > 0; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (i % 10 == 9) s_sink.on_flush(s_sink.ctx);
        if (i % 100 == 99) ESP_LOGW(TAG, "%d frames still in use", atomic_load(&s_outstanding));
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_stream) {
        uvc_host_stream_stop(s_stream);
        esp_err_t err = uvc_host_stream_close(s_stream);
        for (int i = 0; err == ESP_ERR_INVALID_STATE && i < 50; i++) {
            vTaskDelay(pdMS_TO_TICKS(20));
            err = uvc_host_stream_close(s_stream);
        }
        if (err != ESP_OK)
            ESP_LOGE(TAG, "close: %s", esp_err_to_name(err));
        s_stream = NULL;
    }
    xSemaphoreGive(s_lock);
}

#define URBS 3

// usb_host_uvc 2.x frees its transfers twice when it cannot allocate them all, which destroys the heap.
// So this tries it first. A transfer is rounded up to whole packets of at most 3 KB.
static bool room_for_transfers(size_t urb_size)
{
    void *p[URBS];
    bool ok = true;
    for (int i = 0; i < URBS; i++)
        ok &= (p[i] = heap_caps_malloc(urb_size + 3 * 1024, MALLOC_CAP_DMA | MALLOC_CAP_CACHE_ALIGNED | MALLOC_CAP_INTERNAL)) != NULL;
    for (int i = 0; i < URBS; i++) heap_caps_free(p[i]);
    return ok;
}

static esp_err_t open_with_urb(size_t urb_size)
{
    if (!room_for_transfers(urb_size)) return ESP_ERR_NO_MEM;
    uvc_host_stream_format_t format;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool found = pick_mode(&s_request, &format);
    xSemaphoreGive(s_lock);
    if (!found) {
        ESP_LOGE(TAG, "this camera has no MJPEG mode the hardware can use");
        return ESP_ERR_NOT_SUPPORTED;
    }
    const size_t frame_size = (size_t)format.h_res * format.v_res / 2;
    const uvc_host_stream_config_t cfg = {
        .event_cb = on_stream_event,
        .frame_cb = on_frame,
        .usb = {.dev_addr = s_addr, .vid = UVC_HOST_ANY_VID, .pid = UVC_HOST_ANY_PID, .uvc_stream_index = 0},
        .vs_format = format,
        .advanced = {.number_of_frame_buffers = FRAME_BUFFERS,
                     .frame_size = frame_size < 256 * 1024 ? 256 * 1024 : frame_size,
                     .frame_heap_caps = VIDEO_CAP_CAMERA,
                     .number_of_urbs = URBS,
                     .urb_size = urb_size},
    };
    s_status.mode = (video_mode_t){VIDEO_FORMAT_MJPEG, format.h_res, format.v_res, format.fps, format.fps};
    uvc_host_stream_hdl_t stream = NULL;
    esp_err_t err = uvc_host_stream_open(&cfg, pdMS_TO_TICKS(5000), &stream);
    if (err != ESP_OK)
        return err;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_stream = stream;
    xSemaphoreGive(s_lock);
    s_last_frame_us = esp_timer_get_time();
    atomic_store(&s_accept, true);
    err = uvc_host_stream_start(stream);
    if (err != ESP_OK) {
        close_stream();
        return err;
    }
    s_status.streaming = true;
    ESP_LOGI(TAG, "streaming %ux%u @ %.0f fps MJPEG", format.h_res, format.v_res, format.fps);
    return ESP_OK;
}

// One transfer holds at most 64 isochronous packets, and small pictures use small packets. Their size
// is only known once the driver has chosen the interface setting.
static esp_err_t open_stream(void)
{
    esp_err_t err = ESP_FAIL;
    for (size_t size = 12 * 1024; size >= 1536; size /= 2) {
        err = open_with_urb(size);
        if (err != ESP_ERR_INVALID_SIZE && err != ESP_ERR_NO_MEM) break;
    }
    return err;
}

// Nothing reports a camera that does not come back from this, so the task asks again after a while.
static void recover(void)
{
    s_status.recovering = true; // for the supervisor: this is not the user pulling the plug
    s_status.connected = false;
    camera_uvc_power_cycle();
}

static void camera_task(void *arg)
{
    int failures = 0;
    for (;;) {
        if (!s_status.connected) {
            const TickType_t wait = s_status.recovering ? pdMS_TO_TICKS(RECOVERY_TIMEOUT_MS) : portMAX_DELAY;
            if (!(xEventGroupWaitBits(s_events, EV_CONNECTED, pdTRUE, pdTRUE, wait) & EV_CONNECTED)) {
                recover();
                continue;
            }
            xEventGroupClearBits(s_events, EV_GONE | EV_REOPEN);
            s_status.connected = true;
            read_identity();
            ESP_LOGI(TAG, "connected: %s %s (%04x:%04x)", s_status.manufacturer, s_status.product, s_status.vid,
                     s_status.pid);
        }
        const esp_err_t err = open_stream();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "cannot start: %s", esp_err_to_name(err));
            const EventBits_t b = xEventGroupWaitBits(s_events, EV_CONNECTED | EV_REOPEN, pdTRUE, pdFALSE, pdMS_TO_TICKS(2000));
            if (b & EV_CONNECTED) {
                xEventGroupClearBits(s_events, EV_GONE); // was about the time before
                failures = 0;
            } else if (++failures >= 5) {
                failures = 0;
                recover();
            }
            continue;
        }
        const uint32_t first = s_status.frames;
        for (;;) {
            const EventBits_t b = xEventGroupWaitBits(s_events, EV_GONE | EV_REOPEN, pdTRUE, pdFALSE, pdMS_TO_TICKS(500));
            if (b & EV_GONE) {
                ESP_LOGW(TAG, "unplugged");
                close_stream();
                s_status.connected = false;
                s_status.recovering = false;
                s_status.reconnects++;
                failures = 0;
                break;
            }
            if (b & EV_REOPEN) {
                close_stream();
                break;
            }
            if (esp_timer_get_time() - s_last_frame_us > STALL_TIMEOUT_MS * 1000LL) {
                ESP_LOGW(TAG, "no frames for %d ms, restarting", STALL_TIMEOUT_MS);
                close_stream();
                if (++failures >= 3) {
                    failures = 0;
                    recover();
                }
                break;
            }
            if (s_status.frames - first > 100) {
                failures = 0;
                s_status.recovering = false;
            }
        }
    }
}

static void usb_task(void *arg)
{
    for (uint32_t flags;;) {
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS)
            usb_host_device_free_all();
    }
}

void camera_uvc_power_cycle(void)
{
    ESP_LOGW(TAG, "USB port power cycle");
    usb_host_lib_set_root_port_power(false);
    vTaskDelay(pdMS_TO_TICKS(1500));
    usb_host_lib_set_root_port_power(true);
}

esp_err_t camera_uvc_start(const video_request_t *request, const video_sink_t *sink)
{
    s_request = *request;
    s_sink = *sink;
    s_events = xEventGroupCreate();
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_events && s_lock, ESP_ERR_NO_MEM, TAG, "no memory");
    const usb_host_config_t host = {.intr_flags = ESP_INTR_FLAG_LOWMED};
    ESP_RETURN_ON_ERROR(usb_host_install(&host), TAG, "usb_host_install");
    ESP_RETURN_ON_FALSE(xTaskCreate(usb_task, "usb_lib", 4096, NULL, 19, NULL) == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    ESP_RETURN_ON_FALSE(xTaskCreate(camera_task, "camera", 5120, NULL, 10, NULL) == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    const uvc_host_driver_config_t uvc = {
        .driver_task_stack_size = 5 * 1024,
        .driver_task_priority = 20, // late handling loses isochronous data for good
        .xCoreID = 0,
        .create_background_task = true,
        .event_cb = on_driver_event,
    };
    return uvc_host_install(&uvc);
}

void camera_uvc_set_request(const video_request_t *request)
{
    s_request = *request;
    xEventGroupSetBits(s_events, EV_REOPEN);
}

void camera_uvc_get_status(video_source_status_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_lock);
}

size_t camera_uvc_get_modes(video_mode_t *out, size_t max)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t n = 0;
    for (; s_status.connected && n < s_info_count && n < max; n++) {
        const uvc_host_frame_info_t *f = &s_infos[n];
        out[n] = (video_mode_t){.format = to_format(f->format), .width = f->h_res, .height = f->v_res};
        fps_range(f, &out[n].fps_min, &out[n].fps_max);
    }
    xSemaphoreGive(s_lock);
    return n;
}

// UVC 1.5 tables A-12, A-13, 3-6 and 3-8.
typedef struct {
    const char *name;
    bool terminal; // camera terminal, else processing unit
    uint8_t selector, bit, size;
    bool is_signed;
} ctrl_def_t;
static const ctrl_def_t CTRLS[CAMERA_CTRL_COUNT] = {
    [CAMERA_CTRL_EXPOSURE_AUTO] = {"exposure_auto", true, 0x02, 1, 1, false},
    [CAMERA_CTRL_EXPOSURE] = {"exposure", true, 0x04, 3, 4, false},
    [CAMERA_CTRL_GAIN] = {"gain", false, 0x04, 9, 2, false},
    [CAMERA_CTRL_BRIGHTNESS] = {"brightness", false, 0x02, 0, 2, true},
    [CAMERA_CTRL_CONTRAST] = {"contrast", false, 0x03, 1, 2, false},
    [CAMERA_CTRL_SATURATION] = {"saturation", false, 0x07, 3, 2, false},
    [CAMERA_CTRL_SHARPNESS] = {"sharpness", false, 0x08, 4, 2, false},
    [CAMERA_CTRL_WHITE_BALANCE_AUTO] = {"white_balance_auto", false, 0x0B, 12, 1, false},
    [CAMERA_CTRL_WHITE_BALANCE] = {"white_balance", false, 0x0A, 6, 2, false},
    [CAMERA_CTRL_BACKLIGHT] = {"backlight", false, 0x01, 8, 2, false},
    [CAMERA_CTRL_POWER_LINE] = {"power_line", false, 0x05, 10, 1, false},
};

const char *camera_uvc_control_name(camera_ctrl_t c) { return c < CAMERA_CTRL_COUNT ? CTRLS[c].name : NULL; }

// The processing unit has no type to search for, so its id comes from the descriptor. Needs s_lock.
static esp_err_t find_unit(const ctrl_def_t *d, uint8_t *id)
{
    if (d->terminal)
        return uvc_host_stream_find_terminal(s_stream, UVC_HOST_ITT_CAMERA, id);
    static uint8_t cached_addr, cached_id;
    if (cached_addr == s_addr && cached_id) {
        *id = cached_id;
        return ESP_OK;
    }
    usb_host_client_handle_t client;
    const usb_host_client_config_t c = {.max_num_event_msg = 5, .async = {.client_event_callback = noop}};
    ESP_RETURN_ON_ERROR(usb_host_client_register(&c, &client), TAG, "client");
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    usb_device_handle_t dev;
    if (usb_host_device_open(client, s_addr, &dev) == ESP_OK) {
        const usb_config_desc_t *cfg;
        if (usb_host_get_active_config_descriptor(dev, &cfg) == ESP_OK) {
            const uint8_t *p = (const uint8_t *)cfg;
            bool in_vc = false;
            for (size_t o = 0; o + 3 < cfg->wTotalLength && p[o]; o += p[o]) {
                if (p[o + 1] == 0x04) // interface: class video, subclass control
                    in_vc = p[o + 5] == 0x0E && p[o + 6] == 0x01;
                else if (in_vc && p[o + 1] == 0x24 && p[o + 2] == 0x05) { // CS_INTERFACE, VC_PROCESSING_UNIT
                    cached_id = *id = p[o + 3];
                    cached_addr = s_addr;
                    ret = ESP_OK;
                    break;
                }
            }
        }
        usb_host_device_close(client, dev);
    }
    usb_host_client_deregister(client);
    return ret;
}

static esp_err_t ctrl_get(const ctrl_def_t *d, uint8_t unit, uvc_host_req_code_t req, int32_t *out)
{
    uint8_t b[4] = {0};
    ESP_RETURN_ON_ERROR(uvc_host_stream_unit_ctrl(s_stream, unit, d->selector, req, b, d->size), TAG, "%s", d->name);
    *out = d->size == 1 ? b[0] : d->size == 4 ? (int32_t)(b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24)
         : d->is_signed ? (int16_t)(b[0] | b[1] << 8) : (b[0] | b[1] << 8);
    return ESP_OK;
}

static esp_err_t ctrl_prepare(const ctrl_def_t *d, uint8_t *unit)
{
    if (!s_stream || !s_status.streaming)
        return ESP_ERR_INVALID_STATE;
    bool ok = false;
    if (find_unit(d, unit) != ESP_OK || uvc_host_stream_unit_supports_control(s_stream, *unit, d->bit, &ok) != ESP_OK || !ok)
        return ESP_ERR_NOT_SUPPORTED;
    return ESP_OK;
}

esp_err_t camera_uvc_get_control(camera_ctrl_t ctrl, camera_ctrl_info_t *out)
{
    if (ctrl >= CAMERA_CTRL_COUNT)
        return ESP_ERR_INVALID_ARG;
    const ctrl_def_t *d = &CTRLS[ctrl];
    *out = (camera_ctrl_info_t){.name = d->name, .max = 1, .step = 1};
    uint8_t unit;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = ctrl_prepare(d, &unit);
    if (err == ESP_OK)
        err = ctrl_get(d, unit, UVC_HOST_REQ_GET_CUR, &out->value);
    if (err == ESP_OK) {
        out->supported = true;
        if (ctrl == CAMERA_CTRL_EXPOSURE_AUTO)
            out->value = out->value != 1 && out->value != 4; // bitmap: 1 manual, 2 auto, 4 shutter, 8 aperture
        else if (ctrl == CAMERA_CTRL_POWER_LINE)
            out->max = 2;
        else if (d->size > 1) {
            ctrl_get(d, unit, UVC_HOST_REQ_GET_MIN, &out->min);
            ctrl_get(d, unit, UVC_HOST_REQ_GET_MAX, &out->max);
            ctrl_get(d, unit, UVC_HOST_REQ_GET_RES, &out->step);
            ctrl_get(d, unit, UVC_HOST_REQ_GET_DEF, &out->def);
        }
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t camera_uvc_set_control(camera_ctrl_t ctrl, int32_t value)
{
    if (ctrl >= CAMERA_CTRL_COUNT)
        return ESP_ERR_INVALID_ARG;
    const ctrl_def_t *d = &CTRLS[ctrl];
    uint8_t unit;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = ctrl_prepare(d, &unit);
    if (err == ESP_OK) {
        if (ctrl == CAMERA_CTRL_EXPOSURE_AUTO) {
            int32_t modes = 0;
            ctrl_get(d, unit, UVC_HOST_REQ_GET_RES, &modes); // GET_RES returns the supported modes
            value = value ? (modes & 8 ? 8 : 2) : (modes & 1 ? 1 : 4);
        }
        uint8_t b[4] = {value, value >> 8, value >> 16, value >> 24};
        err = uvc_host_stream_unit_ctrl(s_stream, unit, d->selector, UVC_HOST_REQ_SET_CUR, b, d->size);
    }
    xSemaphoreGive(s_lock);
    return err;
}
