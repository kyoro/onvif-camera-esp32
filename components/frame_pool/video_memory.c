// SPDX-License-Identifier: Apache-2.0
#include "video_memory.h"

#include "esp_attr.h"
#include "esp_check.h"
#include "esp_heap_caps_init.h"

#define ALIGNED __attribute__((aligned(128)))
static EXT_RAM_BSS_ATTR uint8_t s_camera[5 * 1024 * 1024 + 256 * 1024] ALIGNED;
// 1080p: 4 raw pictures of 3.0 MB, 22 encoded ones of 356 KB, 3.1 MB for the encoder
static EXT_RAM_BSS_ATTR uint8_t s_pipeline[23 * 1024 * 1024] ALIGNED;
static DRAM_ATTR uint8_t s_encoder[152 * 1024] ALIGNED;

static esp_err_t add(uint32_t cap, uint8_t *p, size_t size)
{
    const uint32_t caps[] = {cap, 0, 0}; // three priorities
    return heap_caps_add_region_with_caps(caps, (intptr_t)p, (intptr_t)p + size);
}

esp_err_t video_memory_init(void)
{
    ESP_RETURN_ON_ERROR(add(VIDEO_CAP_CAMERA, s_camera, sizeof(s_camera)), "memory", "camera");
    ESP_RETURN_ON_ERROR(add(VIDEO_CAP_PIPELINE, s_pipeline, sizeof(s_pipeline)), "memory", "pipeline");
    return add(VIDEO_CAP_ENCODER, s_encoder, sizeof(s_encoder));
}
