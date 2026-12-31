// SPDX-License-Identifier: Apache-2.0
// video tap (256x144) -> LibreYOLO26n for person and bird -> ONVIF motion while a person is seen
//
// The tap only copies its picture. Detection has its own task at the lowest priority, so the video
// and the network interrupt it whenever they need the CPU.
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "http_server.h"
#include "libreyolo26.hpp"
#include "onvif_events.h"
#include "video_pipeline.h"

static const char *TAG = "person";
static const char *const CLASSES[] = {"person", "bird"};
enum { MODEL_W = 256, MODEL_H = 192, MAX_BOXES = 20 };

static uint8_t *s_rgb; // written by the tap while s_busy is false, then read by the detector
static std::atomic<bool> s_busy{true};
static uint16_t s_w, s_h;
static uint32_t s_picture_us;
static int64_t s_pts;
static TaskHandle_t s_task;
// The PSRAM sets the pace: at 1080p a second core saves only 3 % of the time but doubles the CPU load.
static std::atomic<bool> s_two_cores{false};
static std::atomic<uint32_t> s_interval_ms{CONFIG_PERSON_DETECTOR_INTERVAL_MS}; // 0: paused

struct box_t { int cls; float score, x0, y0, x1, y1; }; // 0..1 of the picture
static std::mutex s_lock;
static box_t s_boxes[MAX_BOXES];
static int s_box_count;
static uint32_t s_runs, s_with_person, s_model_ms, s_max_ms, s_delay_ms;
static uint64_t s_sum_ms;
static int64_t s_first, s_last;

static bool wanted(void *) { return s_interval_ms && !s_busy.load(std::memory_order_acquire); }

static void on_picture(const camera_frame_t *f, void *)
{
    s_picture_us = f->cost_us;
    memcpy(s_rgb, f->data, f->stride * f->height);
    s_w = f->width;
    s_h = f->height;
    s_pts = f->pts_us;
    s_busy.store(true, std::memory_order_release);
    xTaskNotifyGive(s_task);
}

static void detect_task(void *arg)
{
    auto *model = static_cast<dl::Model *>(arg);
    dl::image::ImagePreprocessor pre(model, {0, 0, 0}, {255, 255, 255});
    pre.enable_letterbox({114, 114, 114});
    LibreYOLO26PostProcessor post(model, &pre, CONFIG_PERSON_DETECTOR_SCORE / 100.f, 0.7f, MAX_BOXES);

    TickType_t next = xTaskGetTickCount();
    for (bool seen = false;;) {
        s_busy.store(false, std::memory_order_release);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const int64_t start = esp_timer_get_time();
        const dl::image::img_t img = {.data = s_rgb, .width = s_w, .height = s_h, .pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB888};
        pre.preprocess(img);
        model->run(s_two_cores ? dl::RUNTIME_MODE_MULTI_CORE : dl::RUNTIME_MODE_SINGLE_CORE);
        post.clear_result();
        post.postprocess();
        const int64_t end = esp_timer_get_time();

        bool person = false;
        {
            std::lock_guard<std::mutex> lock(s_lock);
            s_box_count = 0;
            for (const auto &r : post.get_result(s_w, s_h)) {
                if (s_box_count == MAX_BOXES) break;
                s_boxes[s_box_count++] = {r.category, r.score, r.box[0] / (float)s_w, r.box[1] / (float)s_h,
                                          r.box[2] / (float)s_w, r.box[3] / (float)s_h};
                person |= r.category == 0;
            }
            s_model_ms = (end - start) / 1000;
            s_max_ms = std::max(s_max_ms, s_model_ms);
            s_sum_ms += s_model_ms;
            s_delay_ms = (end - s_pts) / 1000;
            s_with_person += person;
            if (!s_runs++) s_first = end;
            s_last = end;
        }
        if (person) onvif_event_trigger_motion(CONFIG_PERSON_DETECTOR_HOLD_MS);
        if (person != seen) ESP_LOGI(TAG, "%s", person ? "person" : "nobody");
        seen = person;
        // At least a few ticks, so that the idle tasks run and feed the watchdog.
        const TickType_t now = xTaskGetTickCount();
        next += pdMS_TO_TICKS(s_interval_ms.load());
        if ((int32_t)(next - now) < 20) next = now + 20;
        vTaskDelay(next - now);
    }
}

// Reading flash needs a stack in internal RAM, which is scarce. So this task ends after loading, and the
// one that stays has its stack in PSRAM.
static void load_task(void *)
{
    const int64_t t0 = esp_timer_get_time();
    auto *model = new dl::Model("model", fbs::MODEL_LOCATION_IN_FLASH_PARTITION);
    model->minimize();
    ESP_ERROR_CHECK(xTaskCreatePinnedToCoreWithCaps(detect_task, "detect", 6 * 1024, model, 1, &s_task, 1, MALLOC_CAP_SPIRAM) == pdPASS
                        ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "model loaded in %lld ms; free PSRAM %u KB, internal %u KB", (esp_timer_get_time() - t0) / 1000,
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024, heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
    vTaskDelete(nullptr);
}

static esp_err_t get_detections(httpd_req_t *req)
{
    if (!http_server_require_auth(req)) return ESP_OK;
    cJSON *j = cJSON_CreateObject(), *a = cJSON_AddArrayToObject(j, "objects");
    {
        std::lock_guard<std::mutex> lock(s_lock);
        cJSON_AddNumberToObject(j, "cores", s_two_cores ? 2 : 1);
        cJSON_AddNumberToObject(j, "runs", s_runs);
        cJSON_AddNumberToObject(j, "runs_with_person", s_with_person);
        cJSON_AddNumberToObject(j, "per_second", s_runs > 1 ? (s_runs - 1) * 1e6 / (s_last - s_first) : 0);
        cJSON_AddNumberToObject(j, "age_ms", s_runs ? (esp_timer_get_time() - s_last) / 1000 : -1);
        cJSON_AddNumberToObject(j, "picture_ms", s_picture_us / 1000.0);
        cJSON_AddNumberToObject(j, "detection_ms", s_model_ms);
        cJSON_AddNumberToObject(j, "detection_avg_ms", s_runs ? s_sum_ms / s_runs : 0);
        cJSON_AddNumberToObject(j, "detection_max_ms", s_max_ms);
        cJSON_AddNumberToObject(j, "picture_to_result_ms", s_delay_ms);
        for (int i = 0; i < s_box_count; i++) {
            const box_t &b = s_boxes[i];
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "class", CLASSES[b.cls]);
            cJSON_AddNumberToObject(o, "score", b.score);
            const float box[] = {b.x0, b.y0, b.x1, b.y1};
            cJSON_AddItemToObject(o, "box", cJSON_CreateFloatArray(box, 4));
            cJSON_AddItemToArray(a, o);
        }
    }
    char *text = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!text) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_sendstr(req, text);
    cJSON_free(text);
    return err;
}

// {"interval_ms": 1000}, 0 pauses. Lasts until the next restart. The content type is required, because
// a browser does not send it from another site without asking first.
static esp_err_t post_detections(httpd_req_t *req)
{
    if (!http_server_require_auth(req)) return ESP_OK;
    char type[40] = "";
    httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type));
    if (strncmp(type, "application/json", 16)) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "application/json expected");
    char *text = http_server_read_body(req, 200);
    if (!text) return ESP_OK;
    cJSON *j = cJSON_Parse(text);
    free(text);
    const cJSON *v = cJSON_GetObjectItem(j, "interval_ms");
    const bool ok = cJSON_IsNumber(v) && (v->valueint == 0 || (v->valueint >= 100 && v->valueint <= 60000));
    if (ok) {
        std::lock_guard<std::mutex> lock(s_lock);
        s_interval_ms = v->valueint;
        const cJSON *cores = cJSON_GetObjectItem(j, "cores");
        if (cJSON_IsNumber(cores)) s_two_cores = cores->valueint != 1;
        s_runs = s_with_person = s_max_ms = s_sum_ms = s_box_count = 0; // the averages belong to one interval
    }
    cJSON_Delete(j);
    if (!ok) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "interval_ms: 0 or 100 to 60000");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t get_page(httpd_req_t *req)
{
    extern const char page[] asm("_binary_detections_html_start");
    if (!http_server_require_auth(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_sendstr(req, page);
}

extern "C" void camera_app_start(void)
{
    s_rgb = (uint8_t *)heap_caps_aligned_alloc(64, MODEL_W * MODEL_H * 3, MALLOC_CAP_SPIRAM);
    assert(s_rgb);
    ESP_ERROR_CHECK(http_server_register("/api/v1/detections", HTTP_GET, get_detections, nullptr));
    ESP_ERROR_CHECK(http_server_register("/api/v1/detections", HTTP_POST, post_detections, nullptr));
    ESP_ERROR_CHECK(http_server_register("/detections", HTTP_GET, get_page, nullptr));
    xTaskCreatePinnedToCore(load_task, "load", 10 * 1024, nullptr, 1, nullptr, 1);
    const camera_tap_config_t cfg = {.max_width = MODEL_W, .max_height = MODEL_H, .format = CAMERA_FRAME_RGB888,
                                     .fps = 30, .wanted = wanted};
    camera_tap_handle_t tap;
    ESP_ERROR_CHECK(video_pipeline_add_tap(&cfg, on_picture, nullptr, &tap));
}
