// SPDX-License-Identifier: Apache-2.0
#include "frame_pool.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

struct frame_pool {
    QueueHandle_t free;
    size_t count;
    uint32_t sized_caps; // for pools whose frames get their memory later
    media_frame_t frames[];
};

static void release_to_pool(media_frame_t *f)
{
    struct frame_pool *pool = f->owner;
    if (pool->sized_caps) {
        heap_caps_free(f->data);
        f->data = NULL;
    }
    xQueueSend(pool->free, &f, 0); // cannot fail: the queue holds every frame
}

static frame_pool_handle_t create(size_t count, size_t size, size_t align, uint32_t heap_caps)
{
    struct frame_pool *pool = heap_caps_calloc(1, sizeof(*pool) + count * sizeof(media_frame_t), MALLOC_CAP_INTERNAL);
    if (!pool)
        return NULL;
    pool->count = count;
    pool->free = xQueueCreate(count, sizeof(media_frame_t *));
    for (size_t i = 0; pool->free && i < count; i++) {
        media_frame_t *f = &pool->frames[i];
        if (size) f->data = heap_caps_aligned_calloc(align, 1, size, heap_caps);
        if (size && !f->data) {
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

frame_pool_handle_t frame_pool_create(size_t count, size_t size, size_t align, uint32_t heap_caps)
{
    return create(count, size, align, heap_caps);
}

frame_pool_handle_t frame_pool_create_sized(size_t count, uint32_t heap_caps)
{
    struct frame_pool *pool = create(count, 0, 0, 0);
    if (pool) pool->sized_caps = heap_caps;
    return pool;
}

media_frame_t *frame_pool_copy_nals(frame_pool_handle_t pool, const media_frame_t *src)
{
    size_t len = 0;
    for (int i = 0; i < src->nal_count; i++) len += src->nals[i].len;
    media_frame_t *f = frame_pool_acquire(pool);
    if (!f) return NULL;
    f->data = heap_caps_malloc(len, pool->sized_caps);
    if (!f->data) {
        media_frame_unref(f);
        return NULL;
    }
    f->capacity = len;
    f->pts_us = src->pts_us;
    f->seq = src->seq;
    f->width = src->width;
    f->height = src->height;
    f->keyframe = src->keyframe;
    for (f->nal_count = 0; f->nal_count < src->nal_count; f->nal_count++) {
        const media_nal_t *n = &src->nals[f->nal_count];
        memcpy(f->data + f->len, n->data, n->len);
        f->nals[f->nal_count] = (media_nal_t){f->data + f->len, n->len};
        f->len += n->len;
    }
    return f;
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
