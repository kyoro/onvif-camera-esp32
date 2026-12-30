// SPDX-License-Identifier: Apache-2.0
// Memory set aside for video, enough for 1080p. In the common heaps the large blocks that a change of
// settings had released could not be found again once something small had moved in between, and the
// video stayed off. Each user has its own heap; heap_caps_free() works as usual.
#pragma once
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// For heap_caps_malloc() and friends, alone. ESP-IDF does not use these bits.
#define VIDEO_CAP_CAMERA (1 << 26)   // PSRAM: the USB driver's JPEG buffers
#define VIDEO_CAP_PIPELINE (1 << 27) // PSRAM: raw and encoded pictures, the encoder's large buffer
#define VIDEO_CAP_ENCODER (1 << 28)  // internal: the encoder's reference lines

esp_err_t video_memory_init(void); // before anything else here is used

#ifdef __cplusplus
}
#endif
