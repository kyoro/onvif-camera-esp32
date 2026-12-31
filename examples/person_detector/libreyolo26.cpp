// Copyright 2026 Kyosuke Inoue
// SPDX-License-Identifier: Apache-2.0
// From https://github.com/kyoro/libreyolo26-esp32
//
// The structure follows yolo11PostProcessor of ESP-DL, MIT License,
// Copyright (c) 2021 Espressif Systems (Shanghai) Co., Ltd. See licenses/esp-dl-LICENSE.txt.
#include "libreyolo26.hpp"
#include "dl_math.hpp"
#include <algorithm>
#include <cmath>

using dl::detect::result_t;

template <typename Box, typename Score>
void LibreYOLO26PostProcessor::parse(dl::TensorBase *box, dl::TensorBase *score, int stride)
{
    const int H = score->shape[1], W = score->shape[2], C = score->shape[3];
    const Box *b = (const Box *)box->data;
    const Score *s = (const Score *)score->data;
    const float box_scale = ldexpf(1.f, box->exponent) * stride;
    const float score_scale = ldexpf(1.f, score->exponent);
    // Compare in the logit domain so that low scores never touch float math.
    const int thr = (int)floorf(dl::math::inverse_sigmoid(m_score_thr) / score_scale);
    const float inv_x = m_image_preprocessor->get_resize_scale_x(true);
    const float inv_y = m_image_preprocessor->get_resize_scale_y(true);
    const int left = m_image_preprocessor->get_border_left();
    const int top = m_image_preprocessor->get_border_top();

    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++, b += 4, s += C) {
            for (int c = 0; c < C; c++) {
                if (s[c] <= thr)
                    continue;
                const float cx = (x + 0.5f) * stride, cy = (y + 0.5f) * stride;
                m_box_list.push_back({c,
                                      dl::math::sigmoid(s[c] * score_scale),
                                      {(int)lroundf((cx - b[0] * box_scale - left) * inv_x),
                                       (int)lroundf((cy - b[1] * box_scale - top) * inv_y),
                                       (int)lroundf((cx + b[2] * box_scale - left) * inv_x),
                                       (int)lroundf((cy + b[3] * box_scale - top) * inv_y)},
                                      {}});
            }
        }
    }
}

void LibreYOLO26PostProcessor::nms_per_class()
{
    m_box_list.sort(dl::detect::greater_box);
    int kept = 0;
    for (auto a = m_box_list.begin(); a != m_box_list.end(); ++a) {
        if (++kept >= m_top_k) {
            m_box_list.erase(std::next(a), m_box_list.end());
            break;
        }
        for (auto b = std::next(a); b != m_box_list.end();) {
            const int w = std::min(a->box[2], b->box[2]) - std::max(a->box[0], b->box[0]);
            const int h = std::min(a->box[3], b->box[3]) - std::max(a->box[1], b->box[1]);
            const float inter = (w > 0 && h > 0) ? (float)w * h : 0.f;
            const bool drop = a->category == b->category &&
                inter > m_nms_thr * (a->box_area() + b->box_area() - inter);
            b = drop ? m_box_list.erase(b) : std::next(b);
        }
    }
}

void LibreYOLO26PostProcessor::postprocess()
{
    static const char *boxes[] = {"box0", "box1", "box2"}, *scores[] = {"score0", "score1", "score2"};
    for (int i = 0; i < 3; i++) {
        dl::TensorBase *b = m_model->get_output(boxes[i]), *s = m_model->get_output(scores[i]);
        const bool b16 = b->dtype == dl::DATA_TYPE_INT16, s16 = s->dtype == dl::DATA_TYPE_INT16;
        const int stride = 8 << i;
        if (b16 && s16)
            parse<int16_t, int16_t>(b, s, stride);
        else if (b16)
            parse<int16_t, int8_t>(b, s, stride);
        else if (s16)
            parse<int8_t, int16_t>(b, s, stride);
        else
            parse<int8_t, int8_t>(b, s, stride);
    }
    nms_per_class();
}
