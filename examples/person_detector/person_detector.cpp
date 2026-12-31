// SPDX-License-Identifier: Apache-2.0
// video tap (256x144) -> LibreYOLO26n for person and bird -> ONVIF motion event and output pins
//
// The tap only copies its picture. Detection has its own task at the lowest priority, so the video
// and the network interrupt it whenever they need the CPU.
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>

#include "app_config.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "http_server.h"
#include "libreyolo26.hpp"
#include "motion_detector.h"
#include "nvs.h"
#include "onvif_events.h"
#include "output_pin.hpp"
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

// Kept in the namespace of the other settings, so that a factory reset clears these too.
#define NVS_NAMESPACE "onvifcam"
struct settings_t {
    uint32_t interval_ms, score, hold_ms;
    bool enabled, event_person, event_bird;
    bool two_cores; // the PSRAM sets the pace: at 1080p this saves only 3 % of the time but doubles the CPU load
};
static settings_t s_set = {CONFIG_PERSON_DETECTOR_INTERVAL_MS, CONFIG_PERSON_DETECTOR_SCORE, CONFIG_PERSON_DETECTOR_HOLD_MS,
                           true, true, false, false}; // under s_lock
static std::atomic<bool> s_enabled{true};
static OutputPin s_person_pin{CONFIG_PERSON_DETECTOR_GPIO_PERSON}, s_bird_pin{CONFIG_PERSON_DETECTOR_GPIO_BIRD},
    s_motion_pin{CONFIG_PERSON_DETECTOR_GPIO_MOTION};

struct box_t { int cls; float score, x0, y0, x1, y1; }; // 0..1 of the picture
static std::mutex s_lock;
static box_t s_boxes[MAX_BOXES];
static int s_box_count;
static uint32_t s_runs, s_with_person, s_model_ms, s_max_ms, s_delay_ms;
static uint64_t s_sum_ms;
static int64_t s_first, s_last;

static bool wanted(void *) { return s_enabled && !s_busy.load(std::memory_order_acquire); }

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

static settings_t settings(void)
{
    std::lock_guard<std::mutex> lock(s_lock);
    return s_set;
}

static void detect_task(void *arg)
{
    auto *model = static_cast<dl::Model *>(arg);
    dl::image::ImagePreprocessor pre(model, {0, 0, 0}, {255, 255, 255});
    pre.enable_letterbox({114, 114, 114});
    LibreYOLO26PostProcessor post(model, &pre, CONFIG_PERSON_DETECTOR_SCORE / 100.f, 0.7f, MAX_BOXES);

    TickType_t begin = xTaskGetTickCount();
    for (bool seen = false;;) {
        s_busy.store(false, std::memory_order_release);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const int64_t start = esp_timer_get_time();
        const settings_t set = settings();
        post.set_score_thr(set.score / 100.f);
        const dl::image::img_t img = {.data = s_rgb, .width = s_w, .height = s_h, .pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB888};
        pre.preprocess(img);
        model->run(set.two_cores ? dl::RUNTIME_MODE_MULTI_CORE : dl::RUNTIME_MODE_SINGLE_CORE);
        post.clear_result();
        post.postprocess();
        const int64_t end = esp_timer_get_time();

        bool person = false, bird = false;
        if (s_enabled) { // may have been switched off meanwhile
            std::lock_guard<std::mutex> lock(s_lock);
            s_box_count = 0;
            for (const auto &r : post.get_result(s_w, s_h)) {
                if (s_box_count == MAX_BOXES) break;
                s_boxes[s_box_count++] = {r.category, r.score, r.box[0] / (float)s_w, r.box[1] / (float)s_h,
                                          r.box[2] / (float)s_w, r.box[3] / (float)s_h};
                person |= r.category == 0;
                bird |= r.category == 1;
            }
            // Under the lock and with the current settings, so that nothing is set after a switch-off.
            if (person && s_set.event_person) s_person_pin.high_for(s_set.hold_ms);
            if (bird && s_set.event_bird) s_bird_pin.high_for(s_set.hold_ms);
            s_model_ms = (end - start) / 1000;
            s_max_ms = std::max(s_max_ms, s_model_ms);
            s_sum_ms += s_model_ms;
            s_delay_ms = (end - s_pts) / 1000;
            s_with_person += person;
            if (!s_runs++) s_first = end;
            s_last = end;
        }
        if ((person && set.event_person) || (bird && set.event_bird)) onvif_event_trigger_motion(set.hold_ms);
        if (person != seen) ESP_LOGI(TAG, "%s", person ? "person" : "nobody");
        seen = person;
        // At least a few ticks, so that the idle tasks run and feed the watchdog. In short steps, so that
        // a new interval applies at once.
        vTaskDelay(20);
        TickType_t now;
        while ((now = xTaskGetTickCount()) - begin < pdMS_TO_TICKS(settings().interval_ms)) vTaskDelay(10);
        const TickType_t interval = pdMS_TO_TICKS(settings().interval_ms);
        begin = now - begin < 2 * interval ? begin + interval : now;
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
        cJSON_AddBoolToObject(j, "enabled", s_set.enabled);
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
    cJSON *pins = cJSON_AddObjectToObject(j, "outputs");
    const struct { const char *name; const OutputPin &pin; } outputs[] = {{"person", s_person_pin}, {"bird", s_bird_pin}, {"motion", s_motion_pin}};
    for (const auto &o : outputs) {
        if (o.pin.pin() < 0) continue;
        cJSON *p = cJSON_AddObjectToObject(pins, o.name);
        cJSON_AddNumberToObject(p, "gpio", o.pin.pin());
        cJSON_AddBoolToObject(p, "high", o.pin.level());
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

static esp_err_t send_config(httpd_req_t *req)
{
    const settings_t s = settings();
    char text[200];
    const auto b = [](bool v) { return v ? "true" : "false"; };
    snprintf(text, sizeof(text), "{\"enabled\":%s,\"interval_ms\":%lu,\"score\":%lu,\"event_person\":%s,\"event_bird\":%s,\"hold_ms\":%lu,\"two_cores\":%s}",
             b(s.enabled), s.interval_ms, s.score, b(s.event_person), b(s.event_bird), s.hold_ms, b(s.two_cores));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, text);
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *message)
{
    char text[80];
    snprintf(text, sizeof(text), "{\"error\":\"%s\"}", message);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, text);
}

static esp_err_t get_config(httpd_req_t *req) { return http_server_require_auth(req) ? send_config(req) : ESP_OK; }

static const char *parse(const cJSON *j, settings_t &s)
{
    const struct { const char *name; uint32_t *value; int min, max; } numbers[] = {
        {"interval_ms", &s.interval_ms, 100, 60000}, {"score", &s.score, 25, 95}, {"hold_ms", &s.hold_ms, 1000, ONVIF_MOTION_MAX_MS}};
    const struct { const char *name; bool *value; } flags[] = {
        {"enabled", &s.enabled}, {"event_person", &s.event_person}, {"event_bird", &s.event_bird}, {"two_cores", &s.two_cores}};
    if (!cJSON_IsObject(j)) return "JSON object";
    for (const cJSON *v = j->child; v; v = v->next) {
        bool known = false;
        for (const auto &n : numbers) {
            if (strcmp(v->string, n.name)) continue;
            if (!cJSON_IsNumber(v) || !(v->valuedouble >= n.min && v->valuedouble <= n.max)) return n.name;
            *n.value = v->valueint;
            known = true;
        }
        for (const auto &f : flags) {
            if (strcmp(v->string, f.name)) continue;
            if (!cJSON_IsBool(v)) return f.name;
            *f.value = cJSON_IsTrue(v);
            known = true;
        }
        if (!known) return "unknown name";
    }
    return nullptr;
}

static bool save(const settings_t &s)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = nvs_set_blob(h, "detector", &s, sizeof(s)) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

static void load(void)
{
    nvs_handle_t h;
    settings_t s;
    size_t size = sizeof(s);
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, "detector", &s, &size) == ESP_OK && size == sizeof(s)) s_set = s;
    nvs_close(h);
    s_enabled = s_set.enabled;
}

// Other web sites cannot send this: browsers ask before a PUT, and nothing here allows it.
static esp_err_t put_config(httpd_req_t *req)
{
    if (!http_server_require_auth(req)) return ESP_OK;
    char *text = http_server_read_body(req, 500);
    if (!text) return ESP_OK;
    cJSON *j = cJSON_Parse(text);
    free(text);
    settings_t s = settings(); // only the HTTP server's task changes them
    const char *bad = parse(j, s);
    cJSON_Delete(j);
    if (bad) {
        char message[48];
        snprintf(message, sizeof(message), "invalid value: %s", bad);
        return send_error(req, "400 Bad Request", message);
    }
    if (!save(s)) return send_error(req, "500 Internal Server Error", "cannot save");
    {
        std::lock_guard<std::mutex> lock(s_lock);
        s_set = s;
        s_enabled = s.enabled;
        if (!s.enabled || !s.event_person) s_person_pin.low();
        if (!s.enabled || !s.event_bird) s_bird_pin.low();
        s_runs = s_with_person = s_max_ms = s_sum_ms = s_box_count = 0; // the averages belong to one setting
    }
    return send_config(req);
}

static esp_err_t get_page(httpd_req_t *req)
{
    extern const char page[] asm("_binary_detections_html_start");
    if (!http_server_require_auth(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    return httpd_resp_sendstr(req, page);
}

static void on_motion(uint32_t hold_ms) { s_motion_pin.high_for(hold_ms); }

// Called after the motion detector has stopped, because main registers its listener first.
static void on_config(uint32_t groups)
{
    if ((groups & APP_CONFIG_MOTION) && !app_config_get().motion_enabled) s_motion_pin.low();
}

extern "C" void camera_app_start(void)
{
    ESP_ERROR_CHECK(s_person_pin.init());
    ESP_ERROR_CHECK(s_bird_pin.init());
    ESP_ERROR_CHECK(s_motion_pin.init());
    ESP_ERROR_CHECK(app_config_add_listener(on_config));
    motion_detector_set_callback(on_motion);
    s_rgb = (uint8_t *)heap_caps_aligned_alloc(64, MODEL_W * MODEL_H * 3, MALLOC_CAP_SPIRAM);
    assert(s_rgb);
    load();
    ESP_ERROR_CHECK(http_server_register("/api/v1/detections", HTTP_GET, get_detections, nullptr));
    ESP_ERROR_CHECK(http_server_register("/api/v1/detections/config", HTTP_GET, get_config, nullptr));
    ESP_ERROR_CHECK(http_server_register("/api/v1/detections/config", HTTP_PUT, put_config, nullptr));
    ESP_ERROR_CHECK(http_server_register("/detections", HTTP_GET, get_page, nullptr));
    xTaskCreatePinnedToCore(load_task, "load", 10 * 1024, nullptr, 1, nullptr, 1);
    const camera_tap_config_t cfg = {.max_width = MODEL_W, .max_height = MODEL_H, .format = CAMERA_FRAME_RGB888,
                                     .fps = 30, .wanted = wanted};
    camera_tap_handle_t tap;
    ESP_ERROR_CHECK(video_pipeline_add_tap(&cfg, on_picture, nullptr, &tap));
}
