// SPDX-License-Identifier: Apache-2.0
// WS-Discovery: answers Probe and Resolve on UDP 3702 and announces the camera with Hello and Bye.
#pragma once
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t onvif_discovery_start(void (*get_scopes)(char *out, size_t size));
void onvif_discovery_bye(void); // before a planned restart

#ifdef __cplusplus
}
#endif
