// SPDX-License-Identifier: Apache-2.0
//
// The picture is averaged into cells, which removes most sensor noise. Each cell is compared with
// its own slowly following background. The change of the whole picture's brightness is taken out
// first, so automatic exposure and clouds do not count; a lamp being switched changes nearly all
// cells and starts over instead of reporting motion.
#include "motion_algorithm.h"

#include <stdlib.h>
#include <string.h>

float motion_threshold(int s) { return 0.15f + (100 - s) * (100 - s) * 0.0006f; } // 50 -> 1.65 %, 100 -> 0.15 %

void motion_reset(motion_state_t *s) { memset(s, 0, sizeof(*s)); }

bool motion_analyze(motion_state_t *s, const uint8_t *g, int width, int height, size_t stride, int sensitivity)
{
    const int cols = width / 2 < MOTION_COLS ? width / 2 : MOTION_COLS, rows = height / 2 < MOTION_ROWS ? height / 2 : MOTION_ROWS;
    if (cols < 4 || rows < 4) return false;
    if (cols != s->cols || rows != s->rows) {
        motion_reset(s);
        s->cols = cols;
        s->rows = rows;
    }
    const int cw = width / cols, ch = height / rows, n = cols * rows;
    static uint16_t cell[MOTION_COLS * MOTION_ROWS]; // one detector at a time
    int64_t shift = 0;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) {
            uint32_t sum = 0;
            for (int y = 0; y < ch; y++) {
                const uint8_t *p = g + (r * ch + y) * stride + c * cw;
                for (int x = 0; x < cw; x++) sum += p[x];
            }
            const int i = r * cols + c;
            cell[i] = sum * 64 / (cw * ch);
            shift += (int)cell[i] - s->background[i];
        }
    if (s->warmup < 5) { // let exposure settle
        memcpy(s->background, cell, n * sizeof(cell[0]));
        s->warmup++;
        s->level = 0;
        return false;
    }
    const int mean = shift / n;
    const int limit = (8 + (100 - sensitivity) / 5) * 64; // grey levels: 50 -> 18
    int changed = 0;
    for (int i = 0; i < n; i++) {
        const int d = (int)cell[i] - s->background[i];
        if (abs(d - mean) > limit) changed++;
        s->background[i] += d / 16; // about 3 s at 5 pictures per second
    }
    s->level = 100.0f * changed / n;
    if (changed > n * 6 / 10) {
        s->warmup = 3;
        s->streak = 0;
        return false;
    }
    s->streak = s->level >= motion_threshold(sensitivity) ? s->streak + 1 : 0;
    return s->streak >= 2; // a single disturbed picture is no motion
}
