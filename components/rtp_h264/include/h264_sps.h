// SPDX-License-Identifier: Apache-2.0
// Writes the sequence parameter set for the ESP32-P4 encoder's bitstream. The encoder's own SPS
// has no colour description, but the pictures are full-range BT.601 because they come from JPEG;
// without the flag players show crushed blacks. Plain C, no ESP-IDF, tested on the host.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t width, height; // visible size
    uint8_t fps;
} h264_sps_params_t;

// NAL unit without start code. Returns its length, or 0 if the buffer is too small.
size_t h264_sps_write(uint8_t *out, size_t size, const h264_sps_params_t *params);
uint8_t h264_level_idc(uint16_t width, uint16_t height, uint8_t fps);

#ifdef __cplusplus
}
#endif
