// SPDX-License-Identifier: Apache-2.0
#include "web_config.h"

#include <string.h>
#include <sys/param.h>

#include "app_config.h"
#include "camera_uvc.h"
#include "diagnostics.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "http_server.h"
#include "jpeg_dht.h"
#include "network_manager.h"
#include "onvif_events.h"
#include "video_pipeline.h"

static const char *TAG = "web";
#define MAX_JSON 4096
extern const char PAGE[] asm("_binary_index_html_start");

static esp_err_t send_json(httpd_req_t *req, cJSON *j)
{
    char *text = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!text) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_sendstr(req, text);
    free(text);
    return err;
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *message)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "error", message);
    httpd_resp_set_status(req, status);
    return send_json(req, j);
}

static esp_err_t send_ok(httpd_req_t *req) { return httpd_resp_set_type(req, "application/json"), httpd_resp_sendstr(req, "{\"ok\":true}"); }

// Browsers attach the saved password to requests that other sites trigger; those carry an Origin.
static bool same_origin(httpd_req_t *req)
{
    char origin[128], host[96];
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) == ESP_ERR_NOT_FOUND) return true;
    const char *o = strstr(origin, "://");
    return o && httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) == ESP_OK && !strcasecmp(o + 3, host);
}

// A new camera has no password; the page then has to be reachable to set one.
static bool allowed(httpd_req_t *req)
{
    if (req->method != HTTP_GET && !same_origin(req)) {
        send_error(req, "403 Forbidden", "request from another site");
        return false;
    }
    return !app_config_get().password[0] || http_server_require_auth(req);
}

static cJSON *read_json(httpd_req_t *req)
{
    char *text = http_server_read_body(req, MAX_JSON);
    if (!text) return NULL;
    cJSON *j = cJSON_Parse(text);
    free(text);
    if (!j) send_error(req, "400 Bad Request", "invalid JSON");
    return j;
}

static void restart_soon(void)
{
    static esp_timer_handle_t t;
    const esp_timer_create_args_t a = {.callback = (esp_timer_cb_t)(void *)esp_restart, .name = "restart"};
    if (!t && esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_once(t, 700000);
}

static esp_err_t get_page(httpd_req_t *req)
{
    if (!allowed(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; img-src 'self' blob:");
    return httpd_resp_sendstr(req, PAGE);
}

static esp_err_t get_status(httpd_req_t *req) { return allowed(req) ? send_json(req, diagnostics_status()) : ESP_OK; }
static esp_err_t get_tasks(httpd_req_t *req) { return allowed(req) ? send_json(req, diagnostics_tasks()) : ESP_OK; }
static esp_err_t get_config(httpd_req_t *req) { return allowed(req) ? send_json(req, app_config_to_json()) : ESP_OK; }

static esp_err_t put_config(httpd_req_t *req)
{
    if (!allowed(req)) return ESP_OK;
    cJSON *j = read_json(req);
    if (!j) return ESP_OK;
    const cJSON *pw = cJSON_GetObjectItem(j, "password");
    char bad[40] = "";
    uint32_t groups = 0;
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (!app_config_get().password[0] && !(cJSON_IsString(pw) && pw->valuestring[0])) strcpy(bad, "password");
    else err = app_config_update(j, bad, sizeof(bad), &groups);
    cJSON_Delete(j);
    if (err != ESP_OK) {
        char text[80];
        if (bad[0]) snprintf(text, sizeof(text), "invalid value: %s", bad);
        else strcpy(text, "cannot save");
        return send_error(req, "400 Bad Request", text);
    }
    j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    cJSON_AddBoolToObject(j, "restart_needed", groups & APP_CONFIG_NETWORK);
    // The setup access point ends here: nothing else can be done on it once the network is entered.
    network_status_t net;
    network_manager_get_status(&net);
    const bool restart = net.setup_ap && app_config_get().wifi_ssid[0];
    cJSON_AddBoolToObject(j, "restarting", restart);
    const esp_err_t sent = send_json(req, j);
    if (restart) restart_soon();
    return sent;
}

static esp_err_t post_motion(httpd_req_t *req)
{
    if (!http_server_require_auth(req)) return ESP_OK;
    if (!same_origin(req)) return send_error(req, "403 Forbidden", "request from another site");
    cJSON *j = read_json(req);
    if (!j) return ESP_OK;
    const cJSON *a = cJSON_GetObjectItem(j, "active"), *d = cJSON_GetObjectItem(j, "duration_ms");
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (cJSON_IsBool(a) && (!d || (cJSON_IsNumber(d) && d->valuedouble >= 1 && d->valuedouble <= ONVIF_MOTION_MAX_MS)))
        err = cJSON_IsTrue(a) && d ? onvif_event_trigger_motion(d->valueint) : onvif_event_set_motion(cJSON_IsTrue(a));
    cJSON_Delete(j);
    return err == ESP_OK ? send_ok(req) : send_error(req, "400 Bad Request", "expected {\"active\":bool, \"duration_ms\":1..600000}");
}

static esp_err_t post_input(httpd_req_t *req)
{
    if (!http_server_require_auth(req)) return ESP_OK;
    if (!same_origin(req)) return send_error(req, "403 Forbidden", "request from another site");
    cJSON *j = read_json(req);
    if (!j) return ESP_OK;
    const cJSON *a = cJSON_GetObjectItem(j, "active"), *i = cJSON_GetObjectItem(j, "input");
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (cJSON_IsBool(a) && cJSON_IsNumber(i) && i->valueint >= 0 && i->valueint < ONVIF_DIGITAL_INPUTS)
        err = onvif_event_set_digital_input(i->valueint, cJSON_IsTrue(a));
    cJSON_Delete(j);
    return err == ESP_OK ? send_ok(req) : send_error(req, "400 Bad Request", "expected {\"input\":0..1, \"active\":bool}");
}

static esp_err_t get_controls(httpd_req_t *req)
{
    if (!allowed(req)) return ESP_OK;
    cJSON *o = cJSON_CreateObject();
    for (int c = 0; c < CAMERA_CTRL_COUNT; c++) {
        camera_ctrl_info_t i;
        if (camera_uvc_get_control(c, &i) != ESP_OK) continue;
        cJSON *j = cJSON_AddObjectToObject(o, i.name);
        cJSON_AddNumberToObject(j, "value", i.value);
        cJSON_AddNumberToObject(j, "min", i.min);
        cJSON_AddNumberToObject(j, "max", i.max);
        cJSON_AddNumberToObject(j, "step", i.step);
        cJSON_AddNumberToObject(j, "default", i.def);
    }
    return send_json(req, o);
}

static esp_err_t put_controls(httpd_req_t *req)
{
    if (!allowed(req)) return ESP_OK;
    cJSON *j = read_json(req);
    if (!j) return ESP_OK;
    esp_err_t err = cJSON_IsObject(j) ? ESP_OK : ESP_ERR_INVALID_ARG;
    char text[96] = "expected {\"control\":number}";
    for (const cJSON *v = j->child; v && err == ESP_OK; v = v->next) {
        int c = 0;
        while (c < CAMERA_CTRL_COUNT && strcmp(camera_uvc_control_name(c), v->string)) c++;
        err = c < CAMERA_CTRL_COUNT && cJSON_IsNumber(v) ? camera_uvc_set_control(c, v->valueint) : ESP_ERR_INVALID_ARG;
        if (err != ESP_OK) snprintf(text, sizeof(text), "%.32s: %s", v->string, esp_err_to_name(err));
    }
    cJSON_Delete(j);
    return err == ESP_OK ? send_ok(req) : send_error(req, "400 Bad Request", text);
}

static esp_err_t post_action(httpd_req_t *req)
{
    if (!http_server_require_auth(req)) return ESP_OK;
    if (!same_origin(req)) return send_error(req, "403 Forbidden", "request from another site");
    const char *action = strrchr(req->uri, '/') + 1;
    if (!strcmp(action, "restart")) restart_soon();
    else if (!strcmp(action, "replug")) camera_uvc_power_cycle();
    else if (!strcmp(action, "drop-wifi")) network_manager_drop_wifi();
    else if (!strcmp(action, "factory-reset")) {
        if (app_config_reset() != ESP_OK) return send_error(req, "500 Internal Server Error", "cannot erase");
        restart_soon();
    } else return send_error(req, "404 Not Found", "no such action");
    ESP_LOGW(TAG, "%s requested", action);
    return send_ok(req);
}

static esp_err_t post_ota(httpd_req_t *req)
{
    if (!http_server_require_auth(req)) return ESP_OK;
    if (!same_origin(req)) return send_error(req, "403 Forbidden", "request from another site");
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part || req->content_len < 100000 || req->content_len > part->size) return send_error(req, "400 Bad Request", "not a firmware image");
    http_server_allow_time(req, 300);
    enum { CHUNK = 16384 };
    char *buf = heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    esp_ota_handle_t ota = 0;
    esp_err_t err = buf ? esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota) : ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "firmware update: %u bytes to %s", req->content_len, part->label);
    for (size_t left = req->content_len; buf && left;) { // after an error too, or the client would not see the answer
        const int n = httpd_req_recv(req, buf, MIN(left, CHUNK));
        if (n <= 0) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        if (err == ESP_OK) err = esp_ota_write(ota, buf, n);
        left -= n;
    }
    free(buf);
    if (err == ESP_OK) {
        err = esp_ota_end(ota); // checks the image's hash
        ota = 0;
    }
    if (ota) esp_ota_abort(ota);
    esp_app_desc_t d;
    if (err == ESP_OK) err = esp_ota_get_partition_description(part, &d);
    if (err == ESP_OK && strcmp(d.project_name, esp_app_get_description()->project_name)) err = ESP_ERR_INVALID_ARG;
    if (err == ESP_OK) err = esp_ota_set_boot_partition(part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "update failed: %s", esp_err_to_name(err));
        return send_error(req, "400 Bad Request", esp_err_to_name(err));
    }
    restart_soon();
    return send_ok(req);
}

static esp_err_t get_snapshot(httpd_req_t *req)
{
    if (!http_server_require_auth(req)) return ESP_OK;
    media_frame_t *f = video_pipeline_get_jpeg();
    if (!f) return send_error(req, "503 Service Unavailable", "no picture");
    // Copied, because the network may be slow and the camera needs its buffer back.
    char *copy = heap_caps_malloc(f->len, MALLOC_CAP_SPIRAM);
    const size_t len = f->len;
    if (copy) memcpy(copy, f->data, len);
    media_frame_unref(f);
    if (!copy) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    // Webcams may leave out the standard Huffman tables, which most programs need.
    esp_err_t err;
    if (jpeg_has_dht((const uint8_t *)copy, len)) {
        err = httpd_resp_send(req, copy, len);
    } else {
        err = httpd_resp_send_chunk(req, copy, 2);
        if (err == ESP_OK) err = httpd_resp_send_chunk(req, (const char *)JPEG_STANDARD_DHT, sizeof(JPEG_STANDARD_DHT));
        if (err == ESP_OK) err = httpd_resp_send_chunk(req, copy + 2, len - 2);
        if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);
    }
    free(copy);
    return err;
}

esp_err_t web_config_start(void)
{
    static const struct { const char *uri; httpd_method_t method; esp_err_t (*handler)(httpd_req_t *); } R[] = {
        {"/", HTTP_GET, get_page}, {"/snapshot.jpg", HTTP_GET, get_snapshot}, {"/api/v1/status", HTTP_GET, get_status},
        {"/api/v1/tasks", HTTP_GET, get_tasks}, {"/api/v1/config", HTTP_GET, get_config}, {"/api/v1/config", HTTP_PUT, put_config},
        {"/api/v1/controls", HTTP_GET, get_controls}, {"/api/v1/controls", HTTP_PUT, put_controls},
        {"/api/v1/events/motion", HTTP_POST, post_motion}, {"/api/v1/events/input", HTTP_POST, post_input},
        {"/api/v1/actions/*", HTTP_POST, post_action}, {"/api/v1/ota", HTTP_POST, post_ota}};
    for (size_t i = 0; i < sizeof(R) / sizeof(R[0]); i++)
        ESP_RETURN_ON_ERROR(http_server_register(R[i].uri, R[i].method, R[i].handler, NULL), TAG, "%s", R[i].uri);
    return ESP_OK;
}
