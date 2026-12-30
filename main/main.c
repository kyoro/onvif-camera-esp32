// SPDX-License-Identifier: Apache-2.0
#include "app_config.h"
#include "camera_uvc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "network_manager.h"
#include "rtsp_server.h"
#include "video_pipeline.h"

void app_main(void)
{
    ESP_ERROR_CHECK(app_config_init());
    const app_config_t c = app_config_get();
    ESP_ERROR_CHECK(network_manager_start());
    const video_pipeline_config_t cfg = {.fps = c.fps, .bitrate = c.bitrate_kbps * 1000, .gop = c.gop, .qp_min = c.qp_min, .qp_max = c.qp_max,
                                         .sub_enabled = c.sub_stream, .sub_bitrate = c.sub_bitrate_kbps * 1000};
    ESP_ERROR_CHECK(video_pipeline_start(&cfg));
    const video_sink_t sink = video_pipeline_sink();
    const video_request_t want = {c.width, c.height, c.fps};
    ESP_ERROR_CHECK(camera_uvc_start(&want, &sink));
    ESP_ERROR_CHECK(rtsp_server_start());
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        video_pipeline_stats_t s;
        rtsp_server_stats_t r;
        video_pipeline_get_stats(&s, true);
        rtsp_server_get_stats(&r, true);
        ESP_LOGI("bench", "cam %.1f enc %.1f fps %.0f kbps dec %lu enc %lu/%lu lat %lu/%lu drop %lu %lu %lu err %lu %lu | rtsp %lu sent %lu skip %lu resync %lu send %lu/%lu us retry %lu | int %u min %u psram %u KB",
                 s.camera_fps, s.encoded_fps, s.bitrate_kbps, s.decode.avg_us, s.encode.avg_us, s.encode.max_us, s.latency.avg_us,
                 s.latency.max_us, s.dropped_decoder, s.dropped_encoder, s.dropped_output, s.decode_errors, s.encode_errors, r.playing,
                 r.sent_frames, r.skipped_frames, r.resyncs, r.send_avg_us, r.send_max_us, r.udp_retries,
                 heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024, heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024,
                 heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
    }
}
