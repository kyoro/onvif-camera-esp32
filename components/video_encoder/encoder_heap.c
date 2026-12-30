// SPDX-License-Identifier: Apache-2.0
// Private memory for the H.264 encoder.
//
// For 1080p the encoder needs one block of about 140 KB of internal RAM. Taken from the common heap,
// that block could not be found again once the encoder had been closed and something small had moved
// into the hole, so changing a setting stopped the video. esp_h264 frees with heap_caps_free(), which
// works for any registered heap; its allocation functions are wrapped by the linker (CMakeLists.txt).
#include <string.h>
#include "encoder_heap.h"
#include "esp_cache.h"
#include "esp_h264_alloc.h"
#include "esp_heap_caps.h"
#include "esp_heap_caps_init.h"

#define HEAP_SIZE (152 * 1024)
#define CAP_ENCODER (1 << 28) // not used by ESP-IDF; keeps everyone else out of this heap
#define LINE 64

static DRAM_ATTR uint8_t s_memory[HEAP_SIZE] __attribute__((aligned(LINE)));

esp_err_t encoder_heap_init(void)
{
    static bool done;
    if (done) return ESP_OK;
    const uint32_t caps[] = {CAP_ENCODER, 0, 0};
    const esp_err_t err = heap_caps_add_region_with_caps(caps, (intptr_t)s_memory, (intptr_t)s_memory + sizeof(s_memory));
    done = err == ESP_OK;
    return err;
}

size_t encoder_heap_free(void) { return heap_caps_get_free_size(CAP_ENCODER); }

static void *take(uint32_t alignment, uint32_t size, uint32_t *actual, uint32_t caps, bool clear)
{
    if (!(caps & MALLOC_CAP_INTERNAL)) return NULL;
    size = (size + LINE - 1) & ~(LINE - 1);
    void *p = heap_caps_aligned_alloc(alignment < LINE ? LINE : alignment, size, CAP_ENCODER);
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
static uint32_t first_choice(uint32_t size, uint32_t caps1, uint32_t caps2) { return size > 4096 ? caps2 : caps1; }

void *__wrap_esp_h264_malloc_prefer(uint32_t n, uint32_t size, uint32_t *actual, uint32_t caps1, uint32_t caps2)
{
    void *p = take(4, n * size, actual, caps1, false);
    if (!p) p = __real_esp_h264_aligned_malloc(4, n, size, actual, first_choice(n * size, caps1, caps2));
    return p ? p : __real_esp_h264_aligned_malloc(4, n, size, actual, caps2);
}

void *__wrap_esp_h264_calloc_prefer(uint32_t n, uint32_t size, uint32_t *actual, uint32_t caps1, uint32_t caps2)
{
    void *p = take(4, n * size, actual, caps1, true);
    if (!p) p = __real_esp_h264_aligned_calloc(4, n, size, actual, first_choice(n * size, caps1, caps2));
    return p ? p : __real_esp_h264_aligned_calloc(4, n, size, actual, caps2);
}
