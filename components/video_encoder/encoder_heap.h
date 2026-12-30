// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stddef.h>
#include "esp_err.h"

esp_err_t encoder_heap_init(void);
size_t encoder_heap_free(void);
