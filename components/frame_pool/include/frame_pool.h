// SPDX-License-Identifier: Apache-2.0
// Reference-counted media buffers. A frame is written once by its producer and then shared
// read-only by every consumer, so nothing on the video path is copied per client.
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MEDIA_FRAME_MAX_NALS 4

typedef struct media_frame media_frame_t;

typedef struct {
    const uint8_t *data; // without start code
    size_t len;
} media_nal_t;

struct media_frame {
    uint8_t *data;
    size_t capacity;
    size_t len;
    int64_t pts_us; // esp_timer time at which the camera frame arrived
    uint32_t seq;
    uint16_t width, height;
    bool keyframe;
    uint8_t nal_count; // H.264 only
    media_nal_t nals[MEDIA_FRAME_MAX_NALS];
    // private
    atomic_int refs;
    void (*release)(media_frame_t *frame);
    void *owner;
};

typedef struct frame_pool *frame_pool_handle_t;

// All memory is allocated here; acquire/release never allocate.
frame_pool_handle_t frame_pool_create(size_t count, size_t size, size_t align, uint32_t heap_caps);
// Every frame must have been released.
void frame_pool_delete(frame_pool_handle_t pool);
// Returns a frame with one reference, or NULL if all are in use. Never blocks.
media_frame_t *frame_pool_acquire(frame_pool_handle_t pool);
// A pool of frames that get memory of the right size when they are filled and give it back on release.
frame_pool_handle_t frame_pool_create_sized(size_t count, uint32_t heap_caps);
// A frame with its own copy of the NAL units of an H.264 picture. NULL if frames or memory have run out.
media_frame_t *frame_pool_copy_nals(frame_pool_handle_t pool, const media_frame_t *src);
size_t frame_pool_available(frame_pool_handle_t pool);
size_t frame_pool_count(frame_pool_handle_t pool);

static inline media_frame_t *media_frame_ref(media_frame_t *f)
{
    atomic_fetch_add_explicit(&f->refs, 1, memory_order_relaxed);
    return f;
}
static inline void media_frame_unref(media_frame_t *f)
{
    if (f && atomic_fetch_sub_explicit(&f->refs, 1, memory_order_acq_rel) == 1)
        f->release(f);
}

#ifdef __cplusplus
}
#endif
