// SPDX-License-Identifier: Apache-2.0
// Measurements of the whole system as JSON, and a supervisor that restarts a stuck camera.
#pragma once
#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t diagnostics_start(void);
cJSON *diagnostics_status(void); // for the web page and monitoring; free with cJSON_Delete()
cJSON *diagnostics_tasks(void);  // CPU share and stack reserve of every task
void diagnostics_print(void);    // one line for the serial log

#ifdef __cplusplus
}
#endif
