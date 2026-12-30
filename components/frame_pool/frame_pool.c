// SPDX-License-Identifier: Apache-2.0
#include "frame_pool.h"

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

struct frame_pool {
    QueueHandle_t free;
    size_t count;
    media_frame_t frames[];
};

static void release_to_pool(media_frame_t *f)
{
    struct frame_pool *pool = f->owner;
    xQueueSend(pool->free, &f, 0); // cannot fail: the queue holds every frame
}

frame_pool_handle_t frame_pool_create(size_t count, size_t size, size_t align, uint32_t heap_caps)
{
    struct frame_pool *pool = heap_caps_calloc(1, sizeof(*pool) + count * sizeof(media_frame_t), MALLOC_CAP_INTERNAL);
    if (!pool)
        return NULL;
    pool->count = count;
    pool->free = xQueueCreate(count, sizeof(media_frame_t *));
    for (size_t i = 0; pool->free && i < count; i++) {
        media_frame_t *f = &pool->frames[i];
        f->data = heap_caps_aligned_calloc(align, 1, size, heap_caps);
        if (!f->data) {
            frame_pool_delete(pool);
            return NULL;
        }
        f->capacity = size;
        f->release = release_to_pool;
        f->owner = pool;
        xQueueSend(pool->free, &f, 0);
    }
    if (!pool->free) {
        heap_caps_free(pool);
        return NULL;
    }
    return pool;
}

void frame_pool_delete(frame_pool_handle_t pool)
{
    if (!pool)
        return;
    for (size_t i = 0; i < pool->count; i++)
        heap_caps_free(pool->frames[i].data);
    vQueueDelete(pool->free);
    heap_caps_free(pool);
}

media_frame_t *frame_pool_acquire(frame_pool_handle_t pool)
{
    media_frame_t *f;
    if (xQueueReceive(pool->free, &f, 0) != pdPASS)
        return NULL;
    f->len = 0;
    f->nal_count = 0;
    f->keyframe = false;
    atomic_store(&f->refs, 1);
    return f;
}

size_t frame_pool_available(frame_pool_handle_t pool) { return uxQueueMessagesWaiting(pool->free); }
size_t frame_pool_count(frame_pool_handle_t pool) { return pool->count; }
