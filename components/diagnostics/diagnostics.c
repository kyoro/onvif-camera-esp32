// SPDX-License-Identifier: Apache-2.0
#include "diagnostics.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app_config.h"
#include "camera_uvc.h"
#include "driver/temperature_sensor.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "motion_detector.h"
#include "network_manager.h"
#include "onvif_events.h"
#include "onvif_server.h"
#include "rtsp_server.h"
#include "video_pipeline.h"

static const char *TAG = "health";

#define INTERVAL_S 5            // averages in the status cover this long
#define ENCODER_STALL_S 30
#define CAMERA_STALL_S 300      // camera_uvc has power-cycled the port many times by then
#define ROLLBACK_S 300
#define PRINT_EVERY 12

#define MAX_TASKS 48
typedef struct {
    char name[16];
    configRUN_TIME_COUNTER_TYPE runtime;
    uint32_t number, stack_free;
    float load;
    int8_t core;
    uint8_t priority;
} task_load_t;

static SemaphoreHandle_t s_lock;
static task_load_t *s_tasks;
static int s_task_count;
static TaskStatus_t *s_raw;
static configRUN_TIME_COUNTER_TYPE s_total;
static float s_cpu[2];
static video_pipeline_stats_t s_video;
static rtsp_server_stats_t s_rtsp;
static temperature_sensor_handle_t s_temp;

// Only this task uses the scheduler's list.
static void measure_cpu(void)
{
    configRUN_TIME_COUNTER_TYPE total;
    const int n = uxTaskGetSystemState(s_raw, MAX_TASKS, &total);
    const configRUN_TIME_COUNTER_TYPE span = total - s_total;
    if (!n || !span) return;
    task_load_t *fresh = calloc(n, sizeof(*fresh));
    if (!fresh) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < n; i++) {
        task_load_t *t = &fresh[i];
        strlcpy(t->name, s_raw[i].pcTaskName, sizeof(t->name));
        t->number = s_raw[i].xTaskNumber;
        t->runtime = s_raw[i].ulRunTimeCounter;
        t->stack_free = s_raw[i].usStackHighWaterMark;
        t->priority = s_raw[i].uxCurrentPriority;
        t->core = s_raw[i].xCoreID == tskNO_AFFINITY ? -1 : s_raw[i].xCoreID;
        configRUN_TIME_COUNTER_TYPE before = 0;
        for (int k = 0; k < s_task_count; k++)
            if (s_tasks[k].number == t->number) before = s_tasks[k].runtime;
        t->load = 100.0f * (t->runtime - before) / span;
        for (int c = 0; c < 2; c++)
            if (s_raw[i].xHandle == xTaskGetIdleTaskHandleForCore(c)) s_cpu[c] = t->load > 100 ? 0 : 100 - t->load;
    }
    memcpy(s_tasks, fresh, n * sizeof(*fresh));
    s_task_count = n;
    s_total = total;
    xSemaphoreGive(s_lock);
    free(fresh);
}

static void timing(cJSON *o, const char *name, const video_timing_t *t)
{
    cJSON *j = cJSON_AddObjectToObject(o, name);
    cJSON_AddNumberToObject(j, "avg", t->avg_us);
    cJSON_AddNumberToObject(j, "max", t->max_us);
}

static double tenth(float v) { return (int)(v * 10 + (v < 0 ? -0.5f : 0.5f)) / 10.0; }

cJSON *diagnostics_status(void)
{
    static const char *const RESET[] = {"unknown", "power", "external", "software", "panic", "interrupt watchdog", "task watchdog",
                                        "watchdog", "deep sleep", "brownout", "sdio", "usb", "jtag", "efuse", "power glitch", "lockup"};
    cJSON *root = cJSON_CreateObject(), *o;
    const app_config_t cfg = app_config_get();
    const esp_reset_reason_t why = esp_reset_reason();
    o = cJSON_AddObjectToObject(root, "device");
    cJSON_AddStringToObject(o, "name", cfg.camera_name);
    cJSON_AddStringToObject(o, "firmware", esp_app_get_description()->version);
    cJSON_AddStringToObject(o, "hostname", app_config_hostname());
    cJSON_AddStringToObject(o, "uuid", app_config_uuid());
    cJSON_AddNumberToObject(o, "uptime_s", esp_timer_get_time() / 1000000);
    cJSON_AddStringToObject(o, "last_reset", why < sizeof(RESET) / sizeof(RESET[0]) ? RESET[why] : "unknown");
    cJSON_AddBoolToObject(o, "password_set", cfg.password[0] != 0);
    cJSON_AddNumberToObject(o, "time", time(NULL));

    video_source_status_t c;
    camera_uvc_get_status(&c);
    o = cJSON_AddObjectToObject(root, "camera");
    cJSON_AddBoolToObject(o, "connected", c.connected);
    cJSON_AddBoolToObject(o, "streaming", c.streaming);
    cJSON_AddStringToObject(o, "manufacturer", c.manufacturer);
    cJSON_AddStringToObject(o, "product", c.product);
    char id[12];
    snprintf(id, sizeof(id), "%04x:%04x", c.vid, c.pid);
    cJSON_AddStringToObject(o, "usb_id", id);
    if (c.streaming) {
        cJSON_AddStringToObject(o, "format", "MJPEG");
        cJSON_AddNumberToObject(o, "width", c.mode.width);
        cJSON_AddNumberToObject(o, "height", c.mode.height);
    }
    cJSON_AddNumberToObject(o, "frame_bytes", c.last_frame_bytes);
    cJSON_AddNumberToObject(o, "frames", c.frames);
    cJSON_AddNumberToObject(o, "bad_frames", c.bad_frames);
    cJSON_AddNumberToObject(o, "dropped_frames", c.dropped_frames);
    cJSON_AddNumberToObject(o, "transfer_errors", c.transfer_errors);
    cJSON_AddNumberToObject(o, "reconnects", c.reconnects);
    video_mode_t *m = calloc(CAMERA_UVC_MAX_MODES, sizeof(*m));
    const size_t n = m ? camera_uvc_get_modes(m, CAMERA_UVC_MAX_MODES) : 0;
    cJSON *a = cJSON_AddArrayToObject(o, "modes");
    static const char *const FORMAT[] = {"MJPEG", "YUY2", "H264", "other"};
    for (size_t i = 0; i < n; i++) {
        cJSON *j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "format", FORMAT[m[i].format]);
        cJSON_AddNumberToObject(j, "width", m[i].width);
        cJSON_AddNumberToObject(j, "height", m[i].height);
        cJSON_AddNumberToObject(j, "fps", tenth(m[i].fps_max));
        cJSON_AddItemToArray(a, j);
    }
    free(m);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    const video_pipeline_stats_t v = s_video;
    const rtsp_server_stats_t r = s_rtsp;
    const float cpu[2] = {s_cpu[0], s_cpu[1]};
    xSemaphoreGive(s_lock);
    o = cJSON_AddObjectToObject(root, "video");
    cJSON_AddNumberToObject(o, "width", v.width);
    cJSON_AddNumberToObject(o, "height", v.height);
    cJSON_AddNumberToObject(o, "sub_width", v.sub_width);
    cJSON_AddNumberToObject(o, "sub_height", v.sub_height);
    cJSON_AddNumberToObject(o, "camera_fps", tenth(v.camera_fps));
    cJSON_AddNumberToObject(o, "encoded_fps", tenth(v.encoded_fps));
    cJSON_AddNumberToObject(o, "bitrate_kbps", (int)v.bitrate_kbps);
    cJSON_AddNumberToObject(o, "sub_bitrate_kbps", (int)v.sub_bitrate_kbps);
    cJSON_AddNumberToObject(o, "encoded", v.encoded);
    cJSON_AddNumberToObject(o, "decode_errors", v.decode_errors);
    cJSON_AddNumberToObject(o, "encode_errors", v.encode_errors);
    cJSON_AddNumberToObject(o, "dropped", v.dropped_decoder + v.dropped_encoder + v.dropped_output);
    timing(o, "decode_us", &v.decode);
    timing(o, "encode_us", &v.encode);
    timing(o, "scale_us", &v.scale);
    timing(o, "latency_us", &v.latency);

    o = cJSON_AddObjectToObject(root, "system");
    a = cJSON_AddArrayToObject(o, "cpu_percent");
    for (int i = 0; i < 2; i++) cJSON_AddItemToArray(a, cJSON_CreateNumber(tenth(cpu[i])));
    cJSON_AddNumberToObject(o, "internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(o, "internal_min_free", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(o, "internal_largest", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(o, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(o, "psram_min_free", heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    float celsius;
    if (s_temp && temperature_sensor_get_celsius(s_temp, &celsius) == ESP_OK) cJSON_AddNumberToObject(o, "temperature", tenth(celsius));

    network_status_t w;
    network_manager_get_status(&w);
    o = cJSON_AddObjectToObject(root, "network");
    cJSON_AddStringToObject(o, "interface", w.interface);
    cJSON_AddStringToObject(o, "ip", w.ip);
    cJSON_AddBoolToObject(o, "setup_ap", w.setup_ap);
    cJSON_AddBoolToObject(o, "ethernet_link", w.eth_link);
    if (w.wifi_connected) {
        cJSON_AddNumberToObject(o, "rssi", w.rssi);
        cJSON_AddNumberToObject(o, "channel", w.wifi_channel);
    }
    cJSON_AddNumberToObject(o, "wifi_disconnects", w.wifi_disconnects);
    cJSON_AddBoolToObject(o, "time_synced", w.time_synced);

    o = cJSON_AddObjectToObject(root, "rtsp");
    cJSON_AddNumberToObject(o, "sent_frames", r.sent_frames);
    cJSON_AddNumberToObject(o, "skipped_frames", r.skipped_frames);
    cJSON_AddNumberToObject(o, "resyncs", r.resyncs);
    cJSON_AddNumberToObject(o, "sessions", r.sessions);
    cJSON_AddNumberToObject(o, "sent_mbytes", r.sent_bytes / 1000000);
    cJSON_AddNumberToObject(o, "auth_failures", r.auth_failures);
    cJSON_AddNumberToObject(o, "send_us", r.send_avg_us);
    cJSON_AddNumberToObject(o, "send_max_us", r.send_max_us);
    rtsp_client_info_t *ci = calloc(RTSP_MAX_CLIENTS, sizeof(*ci));
    const int clients = ci ? rtsp_server_get_clients(ci, RTSP_MAX_CLIENTS) : 0;
    a = cJSON_AddArrayToObject(o, "clients");
    for (int i = 0; i < clients; i++) {
        cJSON *j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "ip", ci[i].ip);
        cJSON_AddStringToObject(j, "state", ci[i].state);
        cJSON_AddStringToObject(j, "stream", ci[i].stream);
        cJSON_AddStringToObject(j, "transport", ci[i].transport);
        cJSON_AddStringToObject(j, "agent", ci[i].agent);
        cJSON_AddNumberToObject(j, "seconds", ci[i].seconds);
        cJSON_AddNumberToObject(j, "frames", ci[i].frames);
        cJSON_AddItemToArray(a, j);
    }
    free(ci);

    onvif_events_stats_t e;
    onvif_events_get_stats(&e);
    o = cJSON_AddObjectToObject(root, "events");
    cJSON_AddBoolToObject(o, "motion", onvif_event_motion_active());
    cJSON_AddNumberToObject(o, "subscriptions", e.subscriptions);
    cJSON_AddNumberToObject(o, "sent", e.delivered);
    cJSON_AddNumberToObject(o, "dropped", e.dropped);
    cJSON_AddNumberToObject(o, "expired", e.expired);
    cJSON_AddNumberToObject(o, "delay_us", e.delay_avg_us);
    cJSON_AddNumberToObject(o, "delay_max_us", e.delay_max_us);
    motion_detector_stats_t md;
    motion_detector_get_stats(&md);
    o = cJSON_AddObjectToObject(root, "motion_detector");
    cJSON_AddBoolToObject(o, "running", md.running);
    cJSON_AddNumberToObject(o, "level", (int)(md.level * 100) / 100.0);
    cJSON_AddNumberToObject(o, "threshold", (int)(md.threshold * 100) / 100.0);
    cJSON_AddNumberToObject(o, "detections", md.detections);
    cJSON_AddNumberToObject(o, "analyzed", md.analyzed);
    cJSON_AddNumberToObject(o, "cost_us", md.cost_us);

    a = cJSON_AddArrayToObject(root, "onvif_calls");
    onvif_call_t *calls = calloc(64, sizeof(*calls));
    const int nc = calls ? onvif_server_get_calls(calls, 64) : 0;
    for (int i = 0; i < nc; i++) {
        cJSON *j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "ip", calls[i].ip);
        cJSON_AddStringToObject(j, "operation", calls[i].operation);
        cJSON_AddNumberToObject(j, "count", calls[i].count);
        cJSON_AddNumberToObject(j, "faults", calls[i].faults);
        cJSON_AddItemToArray(a, j);
    }
    free(calls);
    return root;
}

cJSON *diagnostics_tasks(void)
{
    cJSON *a = cJSON_CreateArray();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_task_count; i++) {
        cJSON *j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "name", s_tasks[i].name);
        cJSON_AddNumberToObject(j, "cpu_percent", tenth(s_tasks[i].load));
        cJSON_AddNumberToObject(j, "core", s_tasks[i].core);
        cJSON_AddNumberToObject(j, "priority", s_tasks[i].priority);
        cJSON_AddNumberToObject(j, "stack_free", s_tasks[i].stack_free);
        cJSON_AddItemToArray(a, j);
    }
    xSemaphoreGive(s_lock);
    return a;
}

void diagnostics_print(void)
{
    network_status_t w;
    network_manager_get_status(&w);
    ESP_LOGI(TAG, "%lld s: camera %.1f fps, H.264 %.1f fps %.0f kbit/s, dropped %lu, CPU %.0f+%.0f %%, RTSP %lu, free %u+%u KB, RSSI %d",
             esp_timer_get_time() / 1000000, s_video.camera_fps, s_video.encoded_fps, s_video.bitrate_kbps,
             s_video.dropped_decoder + s_video.dropped_encoder + s_video.dropped_output, s_cpu[0], s_cpu[1], s_rtsp.playing,
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024, heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024, w.rssi);
}

static void supervisor_task(void *arg)
{
    esp_task_wdt_add(NULL);
    int64_t encoded_at = 0, frame_at = 0;
    uint32_t encoded = 0, frames = 0;
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(esp_ota_get_running_partition(), &state);
    bool on_trial = state == ESP_OTA_IMG_PENDING_VERIFY;
    for (int round = 1;; round++) {
        for (int i = 0; i < INTERVAL_S; i++) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            esp_task_wdt_reset();
        }
        measure_cpu();
        video_pipeline_stats_t v;
        rtsp_server_stats_t r;
        video_pipeline_get_stats(&v, true);
        rtsp_server_get_stats(&r, true);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_video = v;
        s_rtsp = r;
        xSemaphoreGive(s_lock);

        const int64_t now = esp_timer_get_time() / 1000000;
        video_source_status_t c;
        camera_uvc_get_status(&c);
        if (c.frames != frames || (!c.connected && !c.recovering)) frame_at = now; // unplugged is no fault of ours
        if (v.encoded != encoded || c.frames == frames) encoded_at = now;
        frames = c.frames;
        encoded = v.encoded;
        if (now - encoded_at > ENCODER_STALL_S || now - frame_at > CAMERA_STALL_S) {
            ESP_LOGE(TAG, "%s stuck, restarting", now - encoded_at > ENCODER_STALL_S ? "encoder" : "camera");
            esp_restart();
        }
        if (on_trial) { // new firmware must reach the network, or the old one comes back
            network_status_t w;
            network_manager_get_status(&w);
            if ((w.online || w.setup_ap) && now > 30) {
                esp_ota_mark_app_valid_cancel_rollback();
                on_trial = false;
                ESP_LOGI(TAG, "new firmware accepted");
            } else if (now > ROLLBACK_S) {
                ESP_LOGE(TAG, "new firmware has no network, going back");
                esp_ota_mark_app_invalid_rollback_and_reboot();
            }
        }
        if (round % PRINT_EVERY == 0) {
            diagnostics_print();
            network_manager_check();
        }
    }
}

esp_err_t diagnostics_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_tasks = heap_caps_calloc(MAX_TASKS, sizeof(*s_tasks), MALLOC_CAP_SPIRAM);
    s_raw = heap_caps_calloc(MAX_TASKS, sizeof(*s_raw), MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(s_lock && s_tasks && s_raw, ESP_ERR_NO_MEM, TAG, "no memory");
    const temperature_sensor_config_t t = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    if (temperature_sensor_install(&t, &s_temp) == ESP_OK) temperature_sensor_enable(s_temp);
    return xTaskCreate(supervisor_task, "supervisor", 5120, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
