// SPDX-License-Identifier: Apache-2.0
#include "app_config.h"

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/ip4_addr.h"
#include "mbedtls/sha256.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "config";
#define NAMESPACE "onvifcam"

typedef enum { T_STR, T_SECRET, T_IP, T_BOOL, T_INT } type_t;
typedef struct {
    const char *name; // JSON name; the NVS key is its first 15 characters
    type_t type;
    size_t offset, size;
    int32_t min, max;
    uint32_t group;
} field_t;
#define STR(f, t, min, g) {#f, t, offsetof(app_config_t, f), sizeof(((app_config_t *)0)->f), min, sizeof(((app_config_t *)0)->f) - 1, g}
#define BOOL(f, g) {#f, T_BOOL, offsetof(app_config_t, f), 1, 0, 1, g}
#define INT(f, lo, hi, g) {#f, T_INT, offsetof(app_config_t, f), 4, lo, hi, g}
static const field_t FIELDS[] = {
    STR(wifi_ssid, T_STR, 0, APP_CONFIG_NETWORK), STR(wifi_password, T_SECRET, 0, APP_CONFIG_NETWORK),
    BOOL(static_ip, APP_CONFIG_NETWORK), STR(ip, T_IP, 0, APP_CONFIG_NETWORK), STR(netmask, T_IP, 0, APP_CONFIG_NETWORK),
    STR(gateway, T_IP, 0, APP_CONFIG_NETWORK), STR(dns, T_IP, 0, APP_CONFIG_NETWORK),
    STR(ntp_server, T_STR, 0, APP_CONFIG_NETWORK),
    STR(camera_name, T_STR, 1, APP_CONFIG_DEVICE), STR(username, T_STR, 1, APP_CONFIG_DEVICE),
    STR(password, T_SECRET, 8, APP_CONFIG_DEVICE),
    INT(width, 160, 1920, APP_CONFIG_CAMERA), INT(height, 120, 1088, APP_CONFIG_CAMERA),
    INT(fps, 1, 60, APP_CONFIG_CAMERA | APP_CONFIG_ENCODER), INT(bitrate_kbps, 100, 12000, APP_CONFIG_ENCODER),
    INT(gop, 1, 250, APP_CONFIG_ENCODER), INT(qp_min, 0, 51, APP_CONFIG_ENCODER), INT(qp_max, 0, 51, APP_CONFIG_ENCODER),
    BOOL(sub_stream, APP_CONFIG_ENCODER), INT(sub_bitrate_kbps, 50, 4000, APP_CONFIG_ENCODER),
    BOOL(motion_enabled, APP_CONFIG_MOTION), INT(motion_sensitivity, 1, 100, APP_CONFIG_MOTION),
    INT(motion_hold_ms, 500, 120000, APP_CONFIG_MOTION),
};
#define COUNT (sizeof(FIELDS) / sizeof(FIELDS[0]))

static app_config_t s_cfg;
static SemaphoreHandle_t s_lock;
static app_config_listener_t s_listeners[6];
static char s_uuid[37], s_serial[13], s_hostname[24];

static void defaults(app_config_t *c)
{
    *c = (app_config_t){.width = 1920, .height = 1080, .fps = 30, .bitrate_kbps = 4000, .gop = 30, .qp_min = 18, .qp_max = 45,
                        .sub_bitrate_kbps = 512, .motion_enabled = true, .motion_sensitivity = 50, .motion_hold_ms = 5000};
    strlcpy(c->wifi_ssid, CONFIG_ONVIFCAM_WIFI_SSID, sizeof(c->wifi_ssid));
    strlcpy(c->wifi_password, CONFIG_ONVIFCAM_WIFI_PASSWORD, sizeof(c->wifi_password));
    strlcpy(c->username, CONFIG_ONVIFCAM_USERNAME, sizeof(c->username));
    strlcpy(c->password, CONFIG_ONVIFCAM_PASSWORD, sizeof(c->password));
    strlcpy(c->ntp_server, "pool.ntp.org", sizeof(c->ntp_server));
    snprintf(c->camera_name, sizeof(c->camera_name), "USB Camera %s", s_serial + 8);
}

static const char *key(const field_t *f, char out[16])
{
    strlcpy(out, f->name, 16);
    return out;
}

static void identity(void)
{
    uint8_t mac[8] = {0}, h[32];
    esp_efuse_mac_get_default(mac);
    snprintf(s_serial, sizeof(s_serial), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(s_hostname, sizeof(s_hostname), "onvifcam-%02x%02x%02x", mac[3], mac[4], mac[5]);
    uint8_t seed[32] = "onvif-camera-esp32 uuid ";
    memcpy(seed + 24, mac, 6);
    mbedtls_sha256(seed, sizeof(seed), h, 0);
    h[6] = (h[6] & 0x0F) | 0x80; // version 8: vendor-specific hash
    h[8] = (h[8] & 0x3F) | 0x80;
    snprintf(s_uuid, sizeof(s_uuid), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", h[0], h[1], h[2],
             h[3], h[4], h[5], h[6], h[7], h[8], h[9], h[10], h[11], h[12], h[13], h[14], h[15]);
}
const char *app_config_uuid(void) { return s_uuid; }
const char *app_config_serial(void) { return s_serial; }
const char *app_config_hostname(void) { return s_hostname; }

esp_err_t app_config_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "erase");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs");
    s_lock = xSemaphoreCreateMutex();
    identity();
    defaults(&s_cfg);
    nvs_handle_t h;
    if (nvs_open(NAMESPACE, NVS_READONLY, &h) != ESP_OK) return ESP_OK; // never saved
    for (size_t i = 0; i < COUNT; i++) {
        const field_t *f = &FIELDS[i];
        char k[16], *p = (char *)&s_cfg + f->offset;
        int32_t v;
        if (f->type >= T_BOOL) {
            if (nvs_get_i32(h, key(f, k), &v) == ESP_OK && v >= f->min && v <= f->max) {
                if (f->type == T_BOOL) *(bool *)p = v;
                else *(int32_t *)p = v;
            }
        } else {
            size_t n = f->size;
            nvs_get_str(h, key(f, k), p, &n);
        }
    }
    nvs_close(h);
    return ESP_OK;
}

app_config_t app_config_get(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const app_config_t c = s_cfg;
    xSemaphoreGive(s_lock);
    return c;
}

static bool printable(const char *s)
{
    for (; *s; s++)
        if ((uint8_t)*s < 0x20 || *s == 0x7F) return false;
    return true;
}

static bool assign(const field_t *f, const cJSON *v, app_config_t *c)
{
    char *p = (char *)c + f->offset;
    switch (f->type) {
    case T_BOOL:
        if (!cJSON_IsBool(v)) return false;
        *(bool *)p = cJSON_IsTrue(v);
        return true;
    case T_INT:
        if (!cJSON_IsNumber(v) || v->valuedouble < f->min || v->valuedouble > f->max) return false;
        *(int32_t *)p = v->valueint;
        return true;
    default:
        if (!cJSON_IsString(v)) return false;
        const char *s = v->valuestring;
        const size_t n = strlen(s);
        if (n < f->min || n > f->max || !printable(s)) return false;
        ip4_addr_t ip;
        if (f->type == T_IP && n && !ip4addr_aton(s, &ip)) return false;
        strlcpy(p, s, f->size);
        return true;
    }
}

esp_err_t app_config_update(const cJSON *changes, char *error, size_t error_size, uint32_t *groups_out)
{
    if (!cJSON_IsObject(changes)) {
        strlcpy(error, "not an object", error_size);
        return ESP_ERR_INVALID_ARG;
    }
    app_config_t next = app_config_get();
    const app_config_t before = next;
    for (const cJSON *v = changes->child; v; v = v->next) {
        size_t i = 0;
        while (i < COUNT && strcmp(FIELDS[i].name, v->string)) i++;
        if (i == COUNT || !assign(&FIELDS[i], v, &next)) {
            strlcpy(error, v->string, error_size);
            return ESP_ERR_INVALID_ARG;
        }
    }
    const char *bad = next.qp_min > next.qp_max ? "qp_min"
                    : next.static_ip && (!next.ip[0] || !next.netmask[0]) ? "ip"
                    // characters with a meaning in digest headers
                    : strpbrk(next.username, "\"\\:") ? "username" : NULL;
    if (bad) {
        strlcpy(error, bad, error_size);
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NAMESPACE, NVS_READWRITE, &h), TAG, "nvs");
    uint32_t groups = 0;
    esp_err_t err = ESP_OK;
    for (size_t i = 0; i < COUNT && err == ESP_OK; i++) {
        const field_t *f = &FIELDS[i];
        const char *a = (const char *)&before + f->offset, *b = (const char *)&next + f->offset;
        if (f->type >= T_BOOL ? !memcmp(a, b, f->size) : !strcmp(a, b)) continue;
        char k[16];
        groups |= f->group;
        err = f->type == T_BOOL ? nvs_set_i32(h, key(f, k), *(const bool *)b)
            : f->type == T_INT ? nvs_set_i32(h, key(f, k), *(const int32_t *)b) : nvs_set_str(h, key(f, k), b);
    }
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    ESP_RETURN_ON_ERROR(err, TAG, "save");
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg = next;
    xSemaphoreGive(s_lock);
    if (groups_out) *groups_out = groups;
    for (int i = 0; groups && i < 6; i++)
        if (s_listeners[i]) s_listeners[i](groups);
    return ESP_OK;
}

cJSON *app_config_to_json(void)
{
    const app_config_t c = app_config_get();
    cJSON *o = cJSON_CreateObject();
    for (size_t i = 0; i < COUNT; i++) {
        const field_t *f = &FIELDS[i];
        const char *p = (const char *)&c + f->offset;
        if (f->type == T_BOOL) cJSON_AddBoolToObject(o, f->name, *(const bool *)p);
        else if (f->type == T_INT) cJSON_AddNumberToObject(o, f->name, *(const int32_t *)p);
        else if (f->type == T_SECRET) {
            char n[40];
            snprintf(n, sizeof(n), "%s_set", f->name);
            cJSON_AddBoolToObject(o, n, p[0] != 0);
        } else cJSON_AddStringToObject(o, f->name, p);
    }
    return o;
}

esp_err_t app_config_reset(void)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NAMESPACE, NVS_READWRITE, &h), TAG, "nvs");
    esp_err_t err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_add_listener(app_config_listener_t l)
{
    for (int i = 0; i < 6; i++)
        if (!s_listeners[i]) {
            s_listeners[i] = l;
            return ESP_OK;
        }
    return ESP_ERR_NO_MEM;
}
