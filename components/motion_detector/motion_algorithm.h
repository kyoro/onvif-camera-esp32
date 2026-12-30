// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MOTION_COLS 64
#define MOTION_ROWS 48

typedef struct {
    int cols, rows, warmup, streak;
    uint16_t background[MOTION_COLS * MOTION_ROWS]; // 1/64 grey levels
    float level; // percent of cells that changed
} motion_state_t;

float motion_threshold(int sensitivity); // percent
void motion_reset(motion_state_t *s);
// True if this picture shows motion.
bool motion_analyze(motion_state_t *s, const uint8_t *grey, int width, int height, size_t stride, int sensitivity);
