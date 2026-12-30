// SPDX-License-Identifier: Apache-2.0
#include "onvif_events.h"

#include <string.h>
#include <sys/time.h>

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "events";

typedef struct {
    uint32_t id, topics;
    int64_t expires_us;
    int head, count;
    onvif_event_t queue[ONVIF_EVENT_QUEUE];
} subscription_t;

static subscription_t *s_subs;
static SemaphoreHandle_t s_lock;
static void (*s_notify)(void);
static esp_timer_handle_t s_motion_end, s_sweep;
static bool s_motion, s_inputs[ONVIF_DIGITAL_INPUTS];
static int64_t s_motion_until;
static onvif_events_stats_t s_stats;
static uint64_t s_delay_sum;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static int64_t utc_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec * 1000LL + tv.tv_usec / 1000;
}

static void queue(subscription_t *s, const onvif_event_t *e)
{
    if (s->count == ONVIF_EVENT_QUEUE) { // the oldest goes: the latest states matter
        s->head = (s->head + 1) % ONVIF_EVENT_QUEUE;
        s->count--;
        s_stats.dropped++;
    }
    s->queue[(s->head + s->count++) % ONVIF_EVENT_QUEUE] = *e;
}

static void publish(onvif_topic_t topic, uint8_t input, bool state)
{
    const onvif_event_t e = {.topic = topic, .input = input, .state = state, .utc_ms = utc_ms(), .created_us = esp_timer_get_time()};
    s_stats.events++;
    for (int i = 0; i < ONVIF_MAX_SUBSCRIPTIONS; i++)
        if (s_subs[i].id && s_subs[i].topics & 1u << topic) queue(&s_subs[i], &e);
}

static void queue_state(subscription_t *s)
{
    onvif_event_t e = {.initialized = true, .utc_ms = utc_ms(), .created_us = esp_timer_get_time()};
    for (int t = 0; t < ONVIF_TOPIC_COUNT; t++) {
        if (!(s->topics & 1u << t)) continue;
        e.topic = t;
        for (int i = 0; i < (t == ONVIF_TOPIC_DIGITAL_INPUT ? ONVIF_DIGITAL_INPUTS : 1); i++) {
            e.input = i;
            e.state = t == ONVIF_TOPIC_DIGITAL_INPUT ? s_inputs[i] : s_motion;
            queue(s, &e);
        }
    }
}

static void notify(void)
{
    if (s_notify) s_notify();
}

static bool motion_locked(bool active)
{
    if (active == s_motion) return false;
    s_motion = active;
    publish(ONVIF_TOPIC_CELL_MOTION, 0, active);
    publish(ONVIF_TOPIC_MOTION_ALARM, 0, active);
    return true;
}

static esp_err_t motion(bool active, uint32_t duration_ms, bool extend)
{
    ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    lock();
    const int64_t now = esp_timer_get_time();
    const bool changed = motion_locked(active);
    if (active) {
        const int64_t until = now + duration_ms * 1000LL;
        if (changed || !extend || until > s_motion_until) s_motion_until = until;
        esp_timer_stop(s_motion_end);
        esp_timer_start_once(s_motion_end, s_motion_until - now);
    } else {
        esp_timer_stop(s_motion_end);
    }
    unlock();
    if (changed) {
        ESP_LOGI(TAG, "motion %s", active ? "started" : "ended");
        notify();
    }
    return ESP_OK;
}

esp_err_t onvif_event_set_motion(bool active) { return motion(active, ONVIF_MOTION_MAX_MS, false); }

esp_err_t onvif_event_trigger_motion(uint32_t ms)
{
    if (!ms || ms > ONVIF_MOTION_MAX_MS) return ESP_ERR_INVALID_ARG;
    return motion(true, ms, true);
}

bool onvif_event_motion_active(void) { return s_motion; }

esp_err_t onvif_event_set_digital_input(uint8_t input, bool active)
{
    if (input >= ONVIF_DIGITAL_INPUTS) return ESP_ERR_INVALID_ARG;
    ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    lock();
    const bool changed = s_inputs[input] != active;
    s_inputs[input] = active;
    if (changed) publish(ONVIF_TOPIC_DIGITAL_INPUT, input, active);
    unlock();
    if (changed) notify();
    return ESP_OK;
}

static void on_motion_end(void *arg)
{
    lock();
    // A trigger may have extended the time while this callback waited for the lock.
    const bool changed = esp_timer_get_time() >= s_motion_until - 1000 && motion_locked(false);
    unlock();
    if (changed) {
        ESP_LOGI(TAG, "motion ended");
        notify();
    }
}

static subscription_t *find(uint32_t id)
{
    for (int i = 0; id && i < ONVIF_MAX_SUBSCRIPTIONS; i++)
        if (s_subs[i].id == id) return &s_subs[i];
    return NULL;
}

static void sweep(void *arg)
{
    bool any = false;
    lock();
    const int64_t now = esp_timer_get_time();
    for (int i = 0; i < ONVIF_MAX_SUBSCRIPTIONS; i++)
        if (s_subs[i].id && s_subs[i].expires_us < now) {
            s_subs[i].id = 0;
            s_stats.expired++;
            any = true;
        }
    unlock();
    if (any) notify();
}

esp_err_t onvif_events_init(void)
{
    s_subs = heap_caps_calloc(ONVIF_MAX_SUBSCRIPTIONS, sizeof(*s_subs), MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(s_subs, ESP_ERR_NO_MEM, TAG, "no memory");
    const esp_timer_create_args_t m = {.callback = on_motion_end, .name = "motion_end"}, w = {.callback = sweep, .name = "sub_expiry"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&m, &s_motion_end), TAG, "timer");
    ESP_RETURN_ON_ERROR(esp_timer_create(&w, &s_sweep), TAG, "timer");
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_NO_MEM, TAG, "no memory");
    return esp_timer_start_periodic(s_sweep, 1000000);
}

void onvif_events_set_notify(void (*n)(void)) { s_notify = n; }

uint32_t onvif_events_subscribe(uint32_t topics, uint32_t ttl_s)
{
    uint32_t id = 0;
    lock();
    for (int i = 0; i < ONVIF_MAX_SUBSCRIPTIONS && !id; i++) {
        subscription_t *s = &s_subs[i];
        if (s->id) continue;
        do id = esp_random();
        while (!id || find(id));
        s->id = id;
        s->topics = topics;
        s->head = s->count = 0;
        s->expires_us = esp_timer_get_time() + ttl_s * 1000000LL;
        queue_state(s);
    }
    unlock();
    return id;
}

bool onvif_events_renew(uint32_t id, uint32_t ttl_s)
{
    lock();
    subscription_t *s = find(id);
    if (s) s->expires_us = esp_timer_get_time() + ttl_s * 1000000LL;
    unlock();
    return s;
}

void onvif_events_keep_alive(uint32_t id, uint32_t ttl_s)
{
    lock();
    subscription_t *s = find(id);
    const int64_t t = esp_timer_get_time() + ttl_s * 1000000LL;
    if (s && s->expires_us < t) s->expires_us = t;
    unlock();
}

bool onvif_events_unsubscribe(uint32_t id)
{
    lock();
    subscription_t *s = find(id);
    if (s) s->id = 0;
    unlock();
    if (s) notify(); // answers a waiting pull
    return s;
}

bool onvif_events_sync(uint32_t id)
{
    lock();
    subscription_t *s = find(id);
    if (s) queue_state(s);
    unlock();
    if (s) notify();
    return s;
}

bool onvif_events_expiry(uint32_t id, int64_t *utc_s)
{
    lock();
    const subscription_t *s = find(id);
    if (s) *utc_s = (utc_ms() + (s->expires_us - esp_timer_get_time()) / 1000 + 999) / 1000;
    unlock();
    return s;
}

int onvif_events_pending(uint32_t id)
{
    lock();
    const subscription_t *s = find(id);
    const int n = s ? s->count : -1;
    unlock();
    return n;
}

int onvif_events_take(uint32_t id, onvif_event_t *out, int max)
{
    lock();
    subscription_t *s = find(id);
    int n = 0;
    const int64_t now = esp_timer_get_time();
    for (; s && s->count && n < max; n++) {
        out[n] = s->queue[s->head];
        s->head = (s->head + 1) % ONVIF_EVENT_QUEUE;
        s->count--;
        if (!out[n].initialized) {
            const uint32_t d = now - out[n].created_us;
            s_stats.delivered++;
            s_delay_sum += d;
            if (d > s_stats.delay_max_us) s_stats.delay_max_us = d;
        }
    }
    unlock();
    return n;
}

void onvif_events_get_stats(onvif_events_stats_t *o)
{
    lock();
    *o = s_stats;
    o->delay_avg_us = s_stats.delivered ? s_delay_sum / s_stats.delivered : 0;
    for (int i = 0; i < ONVIF_MAX_SUBSCRIPTIONS; i++) o->subscriptions += s_subs[i].id != 0;
    unlock();
}
