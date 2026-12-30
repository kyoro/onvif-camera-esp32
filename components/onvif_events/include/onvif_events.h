// SPDX-License-Identifier: Apache-2.0
// Motion and input events and their ONVIF pull-point subscriptions. This part knows nothing of
// SOAP or HTTP; onvif_server puts it on the wire.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- for event sources: detector, AI, sensors, HTTP, ... Safe from any task. ----

// Starts or ends motion. Repeating a state sends nothing. Motion ends by itself after
// ONVIF_MOTION_MAX_MS, since a stuck state would hide every later motion.
esp_err_t onvif_event_set_motion(bool active);
// Motion for duration_ms from now; a call during motion extends it.
esp_err_t onvif_event_trigger_motion(uint32_t duration_ms);
esp_err_t onvif_event_set_digital_input(uint8_t input_id, bool active);
bool onvif_event_motion_active(void);

#define ONVIF_MOTION_MAX_MS 600000
#define ONVIF_DIGITAL_INPUTS 2

// ---- for the ONVIF server ----

typedef enum { ONVIF_TOPIC_CELL_MOTION, ONVIF_TOPIC_MOTION_ALARM, ONVIF_TOPIC_DIGITAL_INPUT, ONVIF_TOPIC_COUNT } onvif_topic_t;
#define ONVIF_TOPICS_ALL ((1u << ONVIF_TOPIC_COUNT) - 1)
extern const char *const ONVIF_TOPIC_NAMES[ONVIF_TOPIC_COUNT];
// Topics matching an expression in the Concrete or ConcreteSet dialect; 0 if none does.
uint32_t onvif_topic_mask(const char *expression);

typedef struct {
    onvif_topic_t topic;
    uint8_t input;
    bool state, initialized; // initialized: reports the state rather than a change
    int64_t utc_ms;
    int64_t created_us; // to measure the delay
} onvif_event_t;

#define ONVIF_MAX_SUBSCRIPTIONS 8
#define ONVIF_EVENT_QUEUE 32

typedef struct {
    uint32_t subscriptions, events, delivered, dropped, expired;
    uint32_t delay_avg_us, delay_max_us; // state change to response being sent
} onvif_events_stats_t;

esp_err_t onvif_events_init(void);
// Called after something was queued. Must not block.
void onvif_events_set_notify(void (*notify)(void));
// Returns an id that is never 0, or 0 if all places are taken.
uint32_t onvif_events_subscribe(uint32_t topics, uint32_t ttl_s);
bool onvif_events_renew(uint32_t id, uint32_t ttl_s);
void onvif_events_keep_alive(uint32_t id, uint32_t ttl_s); // only ever extends
bool onvif_events_unsubscribe(uint32_t id);
bool onvif_events_sync(uint32_t id); // queues the current state again
bool onvif_events_expiry(uint32_t id, int64_t *utc_s); // false if there is no such subscription
int onvif_events_pending(uint32_t id);
int onvif_events_take(uint32_t id, onvif_event_t *out, int max);
void onvif_events_get_stats(onvif_events_stats_t *out);

#ifdef __cplusplus
}
#endif
