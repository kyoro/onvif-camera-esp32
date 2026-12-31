// Copyright 2026 Kyosuke Inoue
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "dl_detect_postprocessor.hpp"

// LibreYOLO26 head: per scale one box map (l, t, r, b in cells, may be negative)
// and one class-logit map, both NHWC. Needs NMS, unlike Ultralytics' YOLO26.
class LibreYOLO26PostProcessor : public dl::detect::DetectPostprocessor {
    template <typename Box, typename Score>
    void parse(dl::TensorBase *box, dl::TensorBase *score, int stride);
    void nms_per_class();

public:
    using DetectPostprocessor::DetectPostprocessor;
    void postprocess() override;
};
