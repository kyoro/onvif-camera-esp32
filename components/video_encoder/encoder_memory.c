// SPDX-License-Identifier: Apache-2.0
// Makes esp_h264 use the memory set aside for video (video_memory.h). The library frees with
// heap_caps_free(), which works for any heap; its allocation functions are wrapped by the linker
// (CMakeLists.txt). Whatever does not fit is taken from the common heaps as before.
#include <string.h>

#include "esp_cache.h"
#include "esp_h264_alloc.h"
#include "esp_heap_caps.h"
#include "video_memory.h"

#define LINE 128 // the largest cache line

static void *take(uint32_t alignment, uint32_t size, uint32_t *actual, uint32_t caps, bool clear)
{
    size = (size + LINE - 1) & ~(LINE - 1);
    void *p = heap_caps_aligned_alloc(alignment < LINE ? LINE : alignment, size, caps & MALLOC_CAP_INTERNAL ? VIDEO_CAP_ENCODER : VIDEO_CAP_PIPELINE);
    if (!p) return NULL;
    if (clear) memset(p, 0, size);
    esp_cache_msync(p, size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    *actual = size;
    return p;
}

void *__real_esp_h264_aligned_malloc(uint32_t, uint32_t, uint32_t, uint32_t *, uint32_t);
void *__real_esp_h264_aligned_calloc(uint32_t, uint32_t, uint32_t, uint32_t *, uint32_t);

void *__wrap_esp_h264_aligned_malloc(uint32_t alignment, uint32_t n, uint32_t size, uint32_t *actual, uint32_t caps)
{
    void *p = take(alignment, n * size, actual, caps, false);
    return p ? p : __real_esp_h264_aligned_malloc(alignment, n, size, actual, caps);
}

void *__wrap_esp_h264_aligned_calloc(uint32_t alignment, uint32_t n, uint32_t size, uint32_t *actual, uint32_t caps)
{
    void *p = take(alignment, n * size, actual, caps, true);
    return p ? p : __real_esp_h264_aligned_calloc(alignment, n, size, actual, caps);
}

// "Prefer internal" means the common internal RAM only for small things: the deblocking buffer of
// small pictures would otherwise take 100 KB away from the network.
static void *prefer(uint32_t size, uint32_t *actual, uint32_t caps1, uint32_t caps2, bool clear)
{
    void *p = take(4, size, actual, caps1, clear);
    if (!p && size > 4096) p = take(4, size, actual, caps2, clear);
    if (!p) p = __real_esp_h264_aligned_calloc(4, 1, size, actual, size > 4096 ? caps2 : caps1);
    return p ? p : __real_esp_h264_aligned_calloc(4, 1, size, actual, caps2);
}

void *__wrap_esp_h264_malloc_prefer(uint32_t n, uint32_t size, uint32_t *actual, uint32_t caps1, uint32_t caps2)
{
    return prefer(n * size, actual, caps1, caps2, false);
}

void *__wrap_esp_h264_calloc_prefer(uint32_t n, uint32_t size, uint32_t *actual, uint32_t caps1, uint32_t caps2)
{
    return prefer(n * size, actual, caps1, caps2, true);
}
