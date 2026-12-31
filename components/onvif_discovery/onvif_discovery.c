// SPDX-License-Identifier: Apache-2.0
#include "onvif_discovery.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "network_manager.h"
#include "ws_scopes.h"
#include "xml_lite.h"

static const char *TAG = "discovery";
#define PORT 3702
#define MAX_PACKET 4096

static void (*s_get_scopes)(char *, size_t);
static volatile bool s_changed;
static int s_fd = -1;
static uint32_t s_instance, s_message;

static void random_uuid(char out[37])
{
    uint8_t r[16];
    esp_fill_random(r, 16);
    r[6] = (r[6] & 15) | 0x40;
    r[8] = (r[8] & 63) | 0x80;
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7],
             r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
}

typedef enum { HELLO, BYE, PROBE_MATCH, RESOLVE_MATCH } kind_t;

static void send_message(kind_t kind, const char *relates, const char *ip, const struct sockaddr_in *to)
{
    static const char *const ACTION[] = {"Hello", "Bye", "ProbeMatches", "ResolveMatches"};
    char id[37], scopes[512];
    random_uuid(id);
    s_get_scopes(scopes, sizeof(scopes));
    xml_out_t o;
    xml_out_init(&o, 2048);
    xml_printf(&o,
               "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\""
               " xmlns:a=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" xmlns:d=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\""
               " xmlns:dn=\"http://www.onvif.org/ver10/network/wsdl\" xmlns:tds=\"http://www.onvif.org/ver10/device/wsdl\"><s:Header>"
               "<a:MessageID>urn:uuid:%s</a:MessageID>", id);
    if (relates) {
        xml_raw(&o, "<a:RelatesTo>");
        xml_escaped(&o, relates);
        xml_raw(&o, "</a:RelatesTo>");
    }
    xml_printf(&o, "<a:To>%s</a:To><a:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/%s</a:Action>"
                   "<d:AppSequence InstanceId=\"%lu\" MessageNumber=\"%lu\"/></s:Header><s:Body>",
               relates ? "http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous" : "urn:schemas-xmlsoap-org:ws:2005:04:discovery",
               ACTION[kind], (unsigned long)s_instance, (unsigned long)++s_message);
    static const char *const OPEN[] = {"<d:Hello>", "<d:Bye>", "<d:ProbeMatches><d:ProbeMatch>", "<d:ResolveMatches><d:ResolveMatch>"};
    static const char *const CLOSE[] = {"</d:Hello>", "</d:Bye>", "</d:ProbeMatch></d:ProbeMatches>", "</d:ResolveMatch></d:ResolveMatches>"};
    xml_printf(&o, "%s<a:EndpointReference><a:Address>urn:uuid:%s</a:Address></a:EndpointReference>", OPEN[kind], app_config_uuid());
    if (kind != BYE)
        xml_printf(&o, "<d:Types>dn:NetworkVideoTransmitter tds:Device</d:Types><d:Scopes>%s</d:Scopes>"
                       "<d:XAddrs>http://%s/onvif/device_service</d:XAddrs><d:MetadataVersion>1</d:MetadataVersion>", scopes, ip);
    xml_printf(&o, "%s</s:Body></s:Envelope>\n", CLOSE[kind]);
    int fd = s_fd;
    if (relates) { // an answer has to come from the address it names, also with Wi-Fi and Ethernet in one network
        const struct sockaddr_in me = {.sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = inet_addr(ip)};
        const int one = 1;
        fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (fd >= 0) setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (fd < 0 || bind(fd, (const struct sockaddr *)&me, sizeof(me))) {
            if (fd >= 0) close(fd);
            fd = s_fd;
        }
    }
    if (o.ok && sendto(fd, o.data, o.len, 0, (const struct sockaddr *)to, sizeof(*to)) < 0)
        ESP_LOGW(TAG, "%s not sent (%d)", ACTION[kind], errno);
    if (fd != s_fd) close(fd);
    xml_out_free(&o);
}

static void announce(kind_t kind)
{
    esp_netif_t *n[3];
    const int count = network_manager_active_netifs(n, 3);
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = inet_addr("239.255.255.250")};
    for (int i = 0; i < count; i++) {
        esp_netif_ip_info_t ip;
        char addr[16];
        if (esp_netif_get_ip_info(n[i], &ip) != ESP_OK) continue;
        esp_ip4addr_ntoa(&ip.ip, addr, sizeof(addr));
        const struct in_addr via = {.s_addr = ip.ip.addr};
        setsockopt(s_fd, IPPROTO_IP, IP_MULTICAST_IF, &via, sizeof(via));
        send_message(kind, NULL, addr, &to);
    }
}

static int open_socket(void)
{
    const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return -1;
    const int one = 1;
    const uint8_t ttl = 4;
    const struct timeval tv = {.tv_sec = 1};
    const struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(PORT)};
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (bind(fd, (const struct sockaddr *)&a, sizeof(a))) {
        close(fd);
        return -1;
    }
    // Memberships belong to an address, so a new address needs a new socket.
    esp_netif_t *n[3];
    const int count = network_manager_active_netifs(n, 3);
    for (int i = 0; i < count; i++) {
        esp_netif_ip_info_t ip;
        if (esp_netif_get_ip_info(n[i], &ip) != ESP_OK) continue;
        const struct ip_mreq m = {.imr_multiaddr.s_addr = inet_addr("239.255.255.250"), .imr_interface.s_addr = ip.ip.addr};
        if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m))) ESP_LOGW(TAG, "cannot join the multicast group (%d)", errno);
    }
    return fd;
}

static void handle(const char *text, size_t len, const struct sockaddr_in *from)
{
    xml_node_t env, body, op;
    char id[128], ip[16];
    if (!xml_parse(text, len, &env) || !xml_child(&env, "Body", &body) || !xml_first(&body, &op) ||
        !xml_child_text(&env, "Header/MessageID", id, sizeof(id)) || !network_manager_address_for(from->sin_addr.s_addr, ip))
        return;
    if (xml_is(&op, "Probe")) {
        char types[256] = "", want[512] = "", rule[128] = "", have[512];
        xml_node_t sc;
        if (!xml_child_text(&op, "Types", types, sizeof(types))) types[0] = 0;
        if (xml_child(&op, "Scopes", &sc)) {
            if (!xml_text(&sc, want, sizeof(want))) return;
            xml_attr(&sc, "MatchBy", rule, sizeof(rule));
        }
        s_get_scopes(have, sizeof(have));
        if (!ws_types_match(types) || !ws_scopes_match(want, have, rule)) return;
        vTaskDelay(pdMS_TO_TICKS(esp_random() % 100)); // so that many cameras do not answer at once
        send_message(PROBE_MATCH, id, ip, from);
    } else if (xml_is(&op, "Resolve")) {
        char addr[80] = "", own[48];
        xml_child_text(&op, "EndpointReference/Address", addr, sizeof(addr));
        snprintf(own, sizeof(own), "urn:uuid:%s", app_config_uuid());
        if (!strcasecmp(addr, own)) send_message(RESOLVE_MATCH, id, ip, from);
    }
}

static void discovery_task(void *arg)
{
    char *buf = heap_caps_malloc(MAX_PACKET, MALLOC_CAP_SPIRAM);
    for (;;) {
        if (s_changed) {
            s_changed = false;
            if (s_fd >= 0) close(s_fd);
            s_fd = open_socket();
            esp_netif_t *n[1];
            if (s_fd >= 0 && network_manager_active_netifs(n, 1)) {
                announce(HELLO);
                vTaskDelay(pdMS_TO_TICKS(250));
                announce(HELLO); // UDP may lose one
                ESP_LOGI(TAG, "announced urn:uuid:%s", app_config_uuid());
            }
        }
        if (s_fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            s_changed = true; // try again
            continue;
        }
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        const int len = recvfrom(s_fd, buf, MAX_PACKET, 0, (struct sockaddr *)&from, &flen);
        if (len > 0 && len < MAX_PACKET) handle(buf, len, &from);
    }
}

static void on_network(bool online) { s_changed = true; }

void onvif_discovery_bye(void)
{
    if (s_fd >= 0) announce(BYE);
}

esp_err_t onvif_discovery_start(void (*get_scopes)(char *, size_t))
{
    s_get_scopes = get_scopes;
    s_instance = esp_random() & 0x7FFFFFFF; // should grow with every start, but there is no clock yet
    s_changed = true;
    ESP_RETURN_ON_ERROR(network_manager_add_listener(on_network), TAG, "listener");
    ESP_RETURN_ON_ERROR(esp_register_shutdown_handler(onvif_discovery_bye), TAG, "shutdown");
    return xTaskCreate(discovery_task, "discovery", 6144, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
