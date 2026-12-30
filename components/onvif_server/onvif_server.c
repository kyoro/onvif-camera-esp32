// SPDX-License-Identifier: Apache-2.0
// SOAP framing, authentication and dispatch.
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "auth.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "http_server.h"
#include "lwip/sockets.h"
#include "network_manager.h"
#include "onvif_internal.h"

static const char *TAG = "onvif";
#define MAX_REQUEST 16384
#define TOKEN_WINDOW_S 300

static size_t (*s_get_modes)(video_mode_t *, size_t);
static onvif_call_t *s_calls;
#define MAX_CALLS 64
static SemaphoreHandle_t s_lock;

size_t onvif_get_modes(video_mode_t *out, size_t max) { return s_get_modes ? s_get_modes(out, max) : 0; }

void soap_fault(soap_t *s, const char *code, const char *sub, const char *sub2, const char *text)
{
    s->fault_code = code;
    s->fault_subcode = sub;
    s->fault_subcode2 = sub2;
    s->fault_text = text;
}

void soap_utc(char out[25], int64_t t)
{
    const time_t tt = t;
    struct tm tm;
    gmtime_r(&tt, &tm);
    strftime(out, 25, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static const char ENVELOPE[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" xmlns:wsa=\"http://www.w3.org/2005/08/addressing\""
    " xmlns:xs=\"http://www.w3.org/2001/XMLSchema\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\""
    " xmlns:tds=\"" NS_DEVICE "\" xmlns:trt=\"" NS_MEDIA "\" xmlns:tev=\"" NS_EVENTS "\" xmlns:tt=\"http://www.onvif.org/ver10/schema\""
    " xmlns:ter=\"http://www.onvif.org/ver10/error\" xmlns:tns1=\"http://www.onvif.org/ver10/topics\" xmlns:wsnt=\"" NS_WSNT "\""
    " xmlns:wstop=\"http://docs.oasis-open.org/wsn/t-1\">";

esp_err_t soap_send(httpd_req_t *req, const char *status, const char *action, const char *relates, const xml_out_t *body)
{
    if (!body->ok) return httpd_resp_send_500(req);
    xml_out_t o;
    xml_out_init(&o, sizeof(ENVELOPE) + body->len + 512);
    xml_raw(&o, ENVELOPE);
    xml_raw(&o, "<s:Header>");
    if (action) xml_printf(&o, "<wsa:Action>%s</wsa:Action>", action);
    if (relates[0]) {
        xml_raw(&o, "<wsa:RelatesTo>");
        xml_escaped(&o, relates);
        xml_raw(&o, "</wsa:RelatesTo>");
    }
    xml_raw(&o, "</s:Header><s:Body>");
    xml_raw(&o, body->data);
    xml_raw(&o, "</s:Body></s:Envelope>\n");
    esp_err_t err = ESP_FAIL;
    if (o.ok) {
        httpd_resp_set_status(req, status);
        httpd_resp_set_type(req, "application/soap+xml; charset=utf-8");
        err = httpd_resp_send(req, o.data, o.len);
    }
    xml_out_free(&o);
    return err;
}

static uint32_t client_ip(httpd_req_t *req)
{
    struct sockaddr_storage a;
    socklen_t len = sizeof(a);
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&a, &len)) return 0;
#if LWIP_IPV6
    if (a.ss_family == AF_INET6) return ((struct sockaddr_in6 *)&a)->sin6_addr.un.u32_addr[3];
#endif
    return ((struct sockaddr_in *)&a)->sin_addr.s_addr;
}

// A token seen before is only accepted from the same address: some clients send one token with
// several requests, but nobody else may use what they overheard.
static bool replayed(const char *nonce, const char *created, uint32_t ip)
{
    static struct { uint32_t hash, ip; } seen[32];
    static int next;
    uint32_t h = 2166136261u;
    for (const char *p = nonce; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    for (const char *p = created; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    for (int i = 0; i < 32; i++)
        if (seen[i].hash == h) return seen[i].ip != ip;
    seen[next].hash = h; // only the HTTP server's task gets here
    seen[next].ip = ip;
    next = (next + 1) % 32;
    return false;
}

static bool token_valid(const xml_node_t *envelope, const app_config_t *cfg, uint32_t ip)
{
    xml_node_t t, p;
    char user[64], digest[64], nonce[96], created[48] = "", type[128];
    if (!xml_path(envelope, "Header/Security/UsernameToken", &t) || !xml_child_text(&t, "Username", user, sizeof(user)) ||
        !xml_child(&t, "Password", &p) || !xml_text(&p, digest, sizeof(digest)) || !xml_attr(&p, "Type", type, sizeof(type)) ||
        !strstr(type, "#PasswordDigest") || !xml_child_text(&t, "Nonce", nonce, sizeof(nonce)) ||
        !xml_child_text(&t, "Created", created, sizeof(created)))
        return false;
    if (!auth_equal(user, cfg->username) || !auth_wsse_verify(digest, nonce, created, cfg->password)) return false;
    if (network_manager_time_valid()) {
        const int64_t age = time(NULL) - auth_parse_utc(created);
        if (age > TOKEN_WINDOW_S || age < -TOKEN_WINDOW_S) {
            ESP_LOGW(TAG, "token refused: the client's clock differs by %lld s", age);
            return false;
        }
    }
    return !replayed(nonce, created, ip);
}

static void count_call(const char *op, uint32_t ip, bool fault)
{
    char addr[16];
    inet_ntoa_r(ip, addr, sizeof(addr));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int i = 0;
    while (i < MAX_CALLS && s_calls[i].count && (strcmp(s_calls[i].operation, op) || strcmp(s_calls[i].ip, addr))) i++;
    if (i < MAX_CALLS) {
        if (!s_calls[i].count) {
            strlcpy(s_calls[i].operation, op, sizeof(s_calls[i].operation));
            strcpy(s_calls[i].ip, addr);
            ESP_LOGI(TAG, "%s uses %s%s", addr, op, fault ? " (fault)" : "");
        }
        s_calls[i].count++;
        s_calls[i].faults += fault;
    }
    xSemaphoreGive(s_lock);
}

int onvif_server_get_calls(onvif_call_t *out, int max)
{
    int n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    while (n < MAX_CALLS && n < max && s_calls[n].count) {
        out[n] = s_calls[n];
        n++;
    }
    xSemaphoreGive(s_lock);
    return n;
}

static const soap_entry_t *lookup(const soap_entry_t *t, const char *op)
{
    for (; t->name; t++)
        if (!strcmp(t->name, op)) return t;
    return NULL;
}

static void process(soap_t *s, const char *text, size_t len, char *op, size_t op_size)
{
    xml_node_t env, body, node;
    if (!xml_parse(text, len, &env) || !xml_is(&env, "Envelope") || !xml_child(&env, "Body", &body) || !xml_first(&body, &node)) {
        soap_fault(s, "s:Sender", "ter:WellFormed", NULL, "Not a well-formed SOAP request");
        return;
    }
    xml_child_text(&env, "Header/MessageID", s->message_id, sizeof(s->message_id));
    xml_name(&node, op, op_size);
    // The namespace decides, whatever URL the client uses.
    char ns[96] = "";
    xml_namespace(&node, (const xml_node_t *const[]){&body, &env}, 2, ns, sizeof(ns));
    const soap_entry_t *table = !strcmp(ns, NS_DEVICE) ? ONVIF_DEVICE_OPS : !strcmp(ns, NS_MEDIA) ? ONVIF_MEDIA_OPS
                              : !strcmp(ns, NS_EVENTS) || !strcmp(ns, NS_WSNT) ? ONVIF_EVENT_OPS : NULL;
    const soap_entry_t *e = table ? lookup(table, op) : NULL;
    if (!(e && e->open) && !http_server_is_authorized(s->req) && !token_valid(&env, &s->cfg, client_ip(s->req))) {
        soap_fault(s, "s:Sender", "ter:NotAuthorized", NULL, "Sender not authorized");
        return;
    }
    if (!e) {
        soap_fault(s, "s:Receiver", "ter:ActionNotSupported", NULL, "Not supported by this camera");
        return;
    }
    s->body = &node;
    e->run(s);
}

static esp_err_t handle(httpd_req_t *req)
{
    char *text = http_server_read_body(req, MAX_REQUEST);
    if (!text) return ESP_FAIL;
    xml_out_t out;
    xml_out_init(&out, 4096);
    soap_t s = {.req = req, .out = &out, .cfg = app_config_get()};
    http_server_local_ip(req, s.ip);
    char op[48] = "?", challenge[192];
    process(&s, text, req->content_len, op, sizeof(op));
    free(text);
    count_call(op, client_ip(req), s.fault_code);
    esp_err_t err = ESP_OK;
    if (s.fault_code) {
        xml_out_free(&out);
        xml_out_init(&out, 512);
        xml_printf(&out, "<s:Fault><s:Code><s:Value>%s</s:Value><s:Subcode><s:Value>%s</s:Value>", s.fault_code, s.fault_subcode);
        if (s.fault_subcode2) xml_printf(&out, "<s:Subcode><s:Value>%s</s:Value></s:Subcode>", s.fault_subcode2);
        xml_printf(&out, "</s:Subcode></s:Code><s:Reason><s:Text xml:lang=\"en\">%s</s:Text></s:Reason></s:Fault>", s.fault_text);
        const bool denied = !strcmp(s.fault_subcode, "ter:NotAuthorized");
        if (denied) http_server_add_challenge(req, challenge, sizeof(challenge));
        err = soap_send(req, denied ? "401 Unauthorized" : s.fault_code[2] == 'S' ? "400 Bad Request" : "500 Internal Server Error",
                        "http://www.w3.org/2005/08/addressing/soap/fault", s.message_id, &out);
    } else if (!s.deferred) {
        err = soap_send(req, "200 OK", s.action, s.message_id, &out);
    }
    xml_out_free(&out);
    if (s.restart) {
        ESP_LOGW(TAG, "restart requested by a client");
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    }
    return err;
}

static void url_encode(char *out, size_t size, const char *in)
{
    size_t o = 0;
    for (; *in && o + 4 < size; in++) {
        const uint8_t c = *in;
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || strchr("-_.~", c)) out[o++] = c;
        else o += snprintf(out + o, 4, "%%%02X", c);
    }
    out[o] = 0;
}

void onvif_server_scopes(char *out, size_t size)
{
    char name[100];
    url_encode(name, sizeof(name), app_config_get().camera_name);
    snprintf(out, size,
             "onvif://www.onvif.org/type/video_encoder onvif://www.onvif.org/type/Network_Video_Transmitter "
             "onvif://www.onvif.org/Profile/Streaming onvif://www.onvif.org/hardware/ESP32-P4 onvif://www.onvif.org/name/%s "
             "onvif://www.onvif.org/location/", name);
}

esp_err_t onvif_server_start(size_t (*get_modes)(video_mode_t *, size_t))
{
    s_get_modes = get_modes;
    s_lock = xSemaphoreCreateMutex();
    s_calls = heap_caps_calloc(MAX_CALLS, sizeof(*s_calls), MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(s_lock && s_calls, ESP_ERR_NO_MEM, TAG, "no memory");
    ESP_RETURN_ON_ERROR(onvif_event_service_start(), TAG, "events");
    return http_server_register("/onvif/*", HTTP_POST, handle, NULL);
}
