// SPDX-License-Identifier: Apache-2.0
// Pull-point events. A PullMessages that has to wait is parked and its socket detached from the
// HTTP server, so waiting clients cost no task and block nobody. One task answers all of them.
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "auth.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "onvif_events.h"
#include "onvif_internal.h"

static const char *TAG = "onvif_events";

#define MAX_TTL_S 3600
#define DEFAULT_TTL_S 60
#define MAX_WAIT_MS 60000
#define MAX_MESSAGES 32
#define ACTION(x) "http://www.onvif.org/ver10/events/wsdl/" x
#define WSNT_ACTION(x) "http://docs.oasis-open.org/wsn/bw-2/" x

typedef struct {
    httpd_req_t *req; // NULL: free
    uint32_t id;
    int limit;
    int64_t deadline_us;
    char message_id[128];
} waiting_t;

static waiting_t s_waiting[ONVIF_MAX_SUBSCRIPTIONS];
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;

void onvif_event_caps(xml_out_t *o)
{
    xml_printf(o, "<tev:Capabilities WSSubscriptionPolicySupport=\"false\" WSPausableSubscriptionManagerInterfaceSupport=\"false\""
                  " MaxNotificationProducers=\"0\" MaxPullPoints=\"%d\" PersistentNotificationStorage=\"false\"/>", ONVIF_MAX_SUBSCRIPTIONS);
}

static void GetServiceCapabilities(soap_t *s)
{
    xml_raw(s->out, "<tev:GetServiceCapabilitiesResponse>");
    onvif_event_caps(s->out);
    xml_raw(s->out, "</tev:GetServiceCapabilitiesResponse>");
    s->action = ACTION("EventPortType/GetServiceCapabilitiesResponse");
}

static void GetEventProperties(soap_t *s)
{
#define ITEM(n, t) "<tt:SimpleItemDescription Name=\"" n "\" Type=\"" t "\"/>"
#define DESC(src, name) "<tt:MessageDescription IsProperty=\"true\"><tt:Source>" src "</tt:Source><tt:Data>" ITEM(name, "xs:boolean")     "</tt:Data></tt:MessageDescription>"
    xml_raw(s->out,
            "<tev:GetEventPropertiesResponse><tev:TopicNamespaceLocation>http://www.onvif.org/onvif/ver10/topics/topicns.xml</tev:TopicNamespaceLocation>"
            "<wsnt:FixedTopicSet>true</wsnt:FixedTopicSet><wstop:TopicSet>"
            "<tns1:RuleEngine><CellMotionDetector><Motion wstop:topic=\"true\">"
            DESC(ITEM("VideoSourceConfigurationToken", "tt:ReferenceToken") ITEM("VideoAnalyticsConfigurationToken", "tt:ReferenceToken")
                 ITEM("Rule", "xs:string"), "IsMotion")
            "</Motion></CellMotionDetector></tns1:RuleEngine>"
            "<tns1:VideoSource><MotionAlarm wstop:topic=\"true\">" DESC(ITEM("Source", "tt:ReferenceToken"), "State")
            "</MotionAlarm></tns1:VideoSource>"
            "<tns1:Device><Trigger><DigitalInput wstop:topic=\"true\">" DESC(ITEM("InputToken", "tt:ReferenceToken"), "LogicalState")
            "</DigitalInput></Trigger></tns1:Device></wstop:TopicSet>"
            "<wsnt:TopicExpressionDialect>http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet</wsnt:TopicExpressionDialect>"
            "<wsnt:TopicExpressionDialect>http://docs.oasis-open.org/wsn/t-1/TopicExpression/Concrete</wsnt:TopicExpressionDialect>"
            "<tev:MessageContentFilterDialect>http://www.onvif.org/ver10/tev/messageContentFilter/ItemFilter</tev:MessageContentFilterDialect>"
            "<tev:MessageContentSchemaLocation>http://www.onvif.org/onvif/ver10/schema/onvif.xsd</tev:MessageContentSchemaLocation>"
            "</tev:GetEventPropertiesResponse>");
    s->action = ACTION("EventPortType/GetEventPropertiesResponse");
}

// Termination times come as a duration or as an absolute time. Returns seconds from now, 0 if invalid.
static uint32_t ttl(const xml_node_t *body, const char *element)
{
    char v[40];
    if (!xml_child_text(body, element, v, sizeof(v)) || !v[0]) return DEFAULT_TTL_S;
    int64_t t = v[0] == 'P' ? xml_parse_duration_ms(v) / 1000 : auth_parse_utc(v) - time(NULL);
    return t < 1 ? 0 : t > MAX_TTL_S ? MAX_TTL_S : t;
}

static void times(xml_out_t *o, const char *p, bool termination_first, int64_t expires)
{
    char now[25], end[25];
    soap_utc(now, time(NULL));
    soap_utc(end, expires);
    // The order differs between the schemas.
    if (termination_first) xml_printf(o, "<%s:TerminationTime>%s</%s:TerminationTime><%s:CurrentTime>%s</%s:CurrentTime>", p, end, p, p, now, p);
    else xml_printf(o, "<%s:CurrentTime>%s</%s:CurrentTime><%s:TerminationTime>%s</%s:TerminationTime>", p, now, p, p, end, p);
}

static void CreatePullPointSubscription(soap_t *s)
{
    uint32_t topics = ONVIF_TOPICS_ALL;
    xml_node_t f;
    char expr[400];
    if (xml_child(s->body, "Filter", &f)) {
        if (xml_child_text(&f, "MessageContent", expr, sizeof(expr)) && expr[0]) {
            soap_fault(s, "s:Sender", "ter:InvalidArgVal", "ter:InvalidFilterFault", "Message content filters are not supported");
            return;
        }
        if (xml_child_text(&f, "TopicExpression", expr, sizeof(expr)) && expr[0]) {
            topics = onvif_topic_mask(expr);
            if (!topics) {
                soap_fault(s, "s:Sender", "ter:InvalidArgVal", "ter:TopicNotSupportedFault", "The camera has no such topic");
                return;
            }
        }
    }
    const uint32_t t = ttl(s->body, "InitialTerminationTime");
    if (!t) {
        soap_fault(s, "s:Sender", "ter:InvalidArgVal", "ter:UnacceptableInitialTerminationTimeFault", "Invalid termination time");
        return;
    }
    const uint32_t id = onvif_events_subscribe(topics, t);
    if (!id) {
        soap_fault(s, "s:Receiver", "ter:Action", "ter:MaxPullPoints", "Too many subscriptions");
        return;
    }
    xml_printf(s->out, "<tev:CreatePullPointSubscriptionResponse><tev:SubscriptionReference><wsa:Address>http://%s/onvif/subscription/%08lx"
                       "</wsa:Address></tev:SubscriptionReference>", s->ip, (unsigned long)id);
    times(s->out, "wsnt", false, time(NULL) + t);
    xml_raw(s->out, "</tev:CreatePullPointSubscriptionResponse>");
    s->action = ACTION("EventPortType/CreatePullPointSubscriptionResponse");
}

static uint32_t subscription(soap_t *s)
{
    const char *p = strstr(s->req->uri, "/subscription/");
    const uint32_t id = p ? strtoul(p + 14, NULL, 16) : 0;
    int64_t t;
    if (onvif_events_expiry(id, &t)) return id;
    soap_fault(s, "s:Sender", "ter:InvalidArgVal", "ter:ResourceUnknownFault", "No such subscription, or it has expired");
    return 0;
}

static void write_event(xml_out_t *o, const onvif_event_t *e)
{
    char utc[25];
    soap_utc(utc, e->utc_ms / 1000);
    utc[19] = 0; // room for the milliseconds
    xml_printf(o,
               "<wsnt:NotificationMessage><wsnt:Topic Dialect=\"http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet\">%s</wsnt:Topic>"
               "<wsnt:Message><tt:Message UtcTime=\"%s.%03dZ\" PropertyOperation=\"%s\"><tt:Source>",
               ONVIF_TOPIC_NAMES[e->topic], utc, (int)(e->utc_ms % 1000), e->initialized ? "Initialized" : "Changed");
    static const char *const DATA[] = {"IsMotion", "State", "LogicalState"};
    if (e->topic == ONVIF_TOPIC_CELL_MOTION)
        xml_raw(o, "<tt:SimpleItem Name=\"VideoSourceConfigurationToken\" Value=\"video_source_config\"/>"
                   "<tt:SimpleItem Name=\"VideoAnalyticsConfigurationToken\" Value=\"analytics\"/><tt:SimpleItem Name=\"Rule\" Value=\"motion\"/>");
    else if (e->topic == ONVIF_TOPIC_MOTION_ALARM) xml_raw(o, "<tt:SimpleItem Name=\"Source\" Value=\"video_source\"/>");
    else xml_printf(o, "<tt:SimpleItem Name=\"InputToken\" Value=\"input_%d\"/>", e->input);
    xml_printf(o, "</tt:Source><tt:Data><tt:SimpleItem Name=\"%s\" Value=\"%s\"/></tt:Data></tt:Message></wsnt:Message></wsnt:NotificationMessage>",
               DATA[e->topic], e->state ? "true" : "false");
}

static void write_messages(xml_out_t *o, uint32_t id, int limit)
{
    onvif_event_t *e = malloc(sizeof(*e) * limit);
    int64_t expires = time(NULL);
    onvif_events_expiry(id, &expires);
    xml_raw(o, "<tev:PullMessagesResponse>");
    times(o, "tev", false, expires);
    const int n = e ? onvif_events_take(id, e, limit) : 0;
    for (int i = 0; i < n; i++) write_event(o, &e[i]);
    xml_raw(o, "</tev:PullMessagesResponse>");
    free(e);
}

static const char PULL_RESPONSE[] = ACTION("PullPointSubscription/PullMessagesResponse");

static void PullMessages(soap_t *s)
{
    const uint32_t id = subscription(s);
    if (!id) return;
    char v[40] = "";
    int limit = xml_child_text(s->body, "MessageLimit", v, sizeof(v)) ? atoi(v) : MAX_MESSAGES;
    if (limit < 1 || limit > MAX_MESSAGES) limit = MAX_MESSAGES;
    int64_t wait = xml_child_text(s->body, "Timeout", v, sizeof(v)) ? xml_parse_duration_ms(v) : 0;
    if (wait < 0) {
        FAULT_SENDER(s, "ter:InvalidArgVal", "Invalid timeout");
        return;
    }
    if (wait > MAX_WAIT_MS) wait = MAX_WAIT_MS;
    onvif_events_keep_alive(id, wait / 1000 + DEFAULT_TTL_S); // whoever pulls is alive
    s->action = PULL_RESPONSE;
    if (onvif_events_pending(id) > 0 || !wait) {
        write_messages(s->out, id, limit);
        return;
    }
    waiting_t *w = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < ONVIF_MAX_SUBSCRIPTIONS && !w; i++)
        if (!s_waiting[i].req) w = &s_waiting[i];
    httpd_req_t *copy = NULL;
    if (w && httpd_req_async_handler_begin(s->req, &copy) == ESP_OK) {
        *w = (waiting_t){.req = copy, .id = id, .limit = limit, .deadline_us = esp_timer_get_time() + wait * 1000};
        strlcpy(w->message_id, s->message_id, sizeof(w->message_id));
        s->deferred = true;
    }
    xSemaphoreGive(s_lock);
    if (s->deferred) xTaskNotifyGive(s_task); // also catches an event that came in between
    else write_messages(s->out, id, limit);   // no place to wait: an empty answer is valid
}

static void answer_task(void *arg)
{
    TickType_t sleep = portMAX_DELAY;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, sleep);
        sleep = portMAX_DELAY;
        for (int i = 0; i < ONVIF_MAX_SUBSCRIPTIONS; i++) {
            waiting_t w = {0};
            xSemaphoreTake(s_lock, portMAX_DELAY);
            const int64_t left = s_waiting[i].deadline_us - esp_timer_get_time();
            if (s_waiting[i].req) {
                const int pending = onvif_events_pending(s_waiting[i].id);
                if (pending || left <= 0) { // events, time out, or the subscription is gone (-1)
                    w = s_waiting[i];
                    s_waiting[i].req = NULL;
                } else {
                    const TickType_t t = pdMS_TO_TICKS(left / 1000) + 1;
                    if (t < sleep) sleep = t;
                }
            }
            xSemaphoreGive(s_lock);
            if (!w.req) continue;
            xml_out_t o;
            xml_out_init(&o, 4096);
            write_messages(&o, w.id, w.limit);
            const esp_err_t err = soap_send(w.req, "200 OK", PULL_RESPONSE, w.message_id, &o);
            xml_out_free(&o);
            httpd_handle_t server = w.req->handle;
            const int fd = httpd_req_to_sockfd(w.req);
            httpd_req_async_handler_complete(w.req);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "a client left while waiting for events");
                httpd_sess_trigger_close(server, fd);
            }
        }
    }
}

static void Renew(soap_t *s)
{
    const uint32_t id = subscription(s);
    if (!id) return;
    const uint32_t t = ttl(s->body, "TerminationTime");
    if (!t) {
        soap_fault(s, "s:Sender", "ter:InvalidArgVal", "ter:UnacceptableTerminationTimeFault", "Invalid termination time");
        return;
    }
    onvif_events_renew(id, t);
    xml_raw(s->out, "<wsnt:RenewResponse>");
    times(s->out, "wsnt", true, time(NULL) + t);
    xml_raw(s->out, "</wsnt:RenewResponse>");
    s->action = WSNT_ACTION("SubscriptionManager/RenewResponse");
}

static void Unsubscribe(soap_t *s)
{
    const uint32_t id = subscription(s);
    if (!id) return;
    onvif_events_unsubscribe(id);
    xml_raw(s->out, "<wsnt:UnsubscribeResponse/>");
    s->action = WSNT_ACTION("SubscriptionManager/UnsubscribeResponse");
}

static void SetSynchronizationPoint(soap_t *s)
{
    const uint32_t id = subscription(s);
    if (!id) return;
    onvif_events_sync(id);
    xml_raw(s->out, "<tev:SetSynchronizationPointResponse/>");
    s->action = ACTION("PullPointSubscription/SetSynchronizationPointResponse");
}

static void notify(void) { xTaskNotifyGive(s_task); }

esp_err_t onvif_event_service_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock && xTaskCreate(answer_task, "onvif_events", 5120, NULL, 9, &s_task) == pdPASS, ESP_ERR_NO_MEM, TAG, "no memory");
    onvif_events_set_notify(notify);
    return ESP_OK;
}

#define OP(n) {#n, n, false}
const soap_entry_t ONVIF_EVENT_OPS[] = {{"GetServiceCapabilities", GetServiceCapabilities, true}, OP(GetEventProperties),
    OP(CreatePullPointSubscription), OP(PullMessages), OP(Renew), OP(Unsubscribe), OP(SetSynchronizationPoint), {0}};
