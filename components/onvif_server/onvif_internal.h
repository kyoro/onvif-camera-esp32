// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "app_config.h"
#include "esp_http_server.h"
#include "onvif_server.h"
#include "xml_lite.h"

#define NS_DEVICE "http://www.onvif.org/ver10/device/wsdl"
#define NS_MEDIA "http://www.onvif.org/ver10/media/wsdl"
#define NS_EVENTS "http://www.onvif.org/ver10/events/wsdl"
#define NS_WSNT "http://docs.oasis-open.org/wsn/b-2"

typedef struct {
    httpd_req_t *req;
    const xml_node_t *body;  // the request element
    xml_out_t *out;          // content of the SOAP body
    char ip[16];             // own address as the client sees it
    char message_id[128];
    const char *action;      // response wsa:Action
    app_config_t cfg;
    // set for a fault
    const char *fault_code, *fault_subcode, *fault_subcode2, *fault_text;
    bool deferred;           // the answer comes later
    bool restart;
} soap_t;

typedef void (*soap_op_t)(soap_t *s);
typedef struct {
    const char *name;
    soap_op_t run;
    bool open; // allowed without credentials
} soap_entry_t;

extern const soap_entry_t ONVIF_DEVICE_OPS[], ONVIF_MEDIA_OPS[], ONVIF_EVENT_OPS[];

void soap_fault(soap_t *s, const char *code, const char *subcode, const char *subcode2, const char *text);
#define FAULT_SENDER(s, sub, text) soap_fault(s, "s:Sender", "ter:InvalidArgVal", sub, text)
// Sends out as the body of a response. Usable from another task for asynchronous requests.
esp_err_t soap_send(httpd_req_t *req, const char *status, const char *action, const char *relates_to, const xml_out_t *body);
void soap_utc(char out[25], int64_t unix_seconds);

esp_err_t onvif_event_service_start(void);
size_t onvif_get_modes(video_mode_t *out, size_t max);
