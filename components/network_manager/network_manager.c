// SPDX-License-Identifier: Apache-2.0
#include "network_manager.h"

#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "app_config.h"
#include "esp_check.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "mdns.h"

static const char *TAG = "network";

// If the companion chip hangs, only a restart resets it. An access point that is merely off costs
// a restart every ten minutes, which hurts nobody because nobody can reach the camera anyway.
#define OFFLINE_RESTART_S 600

static esp_netif_t *s_wifi, *s_ap, *s_eth;
static network_listener_t s_listeners[4];
static bool s_wifi_up, s_wifi_ip, s_eth_link, s_eth_ip, s_time_synced, s_started;
static uint32_t s_disconnects, s_retries;
static int64_t s_offline_since;
static esp_timer_handle_t s_reconnect;
static const char *s_ntp_server;

static void notify(void)
{
    const bool online = s_wifi_ip || s_eth_ip;
    s_offline_since = online ? 0 : esp_timer_get_time();
    for (int i = 0; i < 4; i++)
        if (s_listeners[i]) s_listeners[i](online);
}

static void reconnect(void *arg) { esp_wifi_connect(); }

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START: esp_wifi_connect(); break;
        case WIFI_EVENT_STA_CONNECTED:
            s_wifi_up = true;
            s_retries = 0;
            // macOS waits 5 s for the IPv6 address of NAME.local if there is none.
            esp_netif_create_ip6_linklocal(s_wifi);
            break;
        case WIFI_EVENT_STA_DISCONNECTED: {
            if (s_wifi_up) s_disconnects++;
            s_wifi_up = false;
            const uint32_t wait = s_retries < 5 ? 500 : s_retries < 20 ? 3000 : 10000;
            if (s_retries++ < 5 || s_retries % 10 == 0)
                ESP_LOGW(TAG, "Wi-Fi lost (reason %d), retrying", ((wifi_event_sta_disconnected_t *)data)->reason);
            esp_timer_stop(s_reconnect);
            esp_timer_start_once(s_reconnect, wait * 1000);
            break;
        }
        }
    } else if (base == ETH_EVENT) {
        if (id == ETHERNET_EVENT_CONNECTED) {
            s_eth_link = true;
            esp_netif_create_ip6_linklocal(s_eth);
            esp_eth_handle_t h = *(esp_eth_handle_t *)data;
            eth_speed_t speed = ETH_SPEED_10M;
            eth_duplex_t duplex = ETH_DUPLEX_HALF;
            esp_eth_ioctl(h, ETH_CMD_G_SPEED, &speed);
            esp_eth_ioctl(h, ETH_CMD_G_DUPLEX_MODE, &duplex);
            ESP_LOGI(TAG, "Ethernet link up, %d Mbit/s %s duplex", speed == ETH_SPEED_100M ? 100 : 10,
                     duplex == ETH_DUPLEX_FULL ? "full" : "half");
        } else if (id == ETHERNET_EVENT_DISCONNECTED) {
            s_eth_link = false;
            ESP_LOGI(TAG, "Ethernet link down");
            // IP_EVENT_ETH_LOST_IP comes two minutes later; until then ONVIF would announce a dead address.
            if (s_eth_ip) {
                s_eth_ip = false;
                notify();
            }
        }
    } else if (base == IP_EVENT) {
        const bool eth = id == IP_EVENT_ETH_GOT_IP || id == IP_EVENT_ETH_LOST_IP;
        if (id == IP_EVENT_STA_GOT_IP || id == IP_EVENT_ETH_GOT_IP) {
            const ip_event_got_ip_t *e = data;
            *(eth ? &s_eth_ip : &s_wifi_ip) = true;
            ESP_LOGI(TAG, "%s: http://" IPSTR "/ or http://%s.local/", eth ? "Ethernet" : "Wi-Fi", IP2STR(&e->ip_info.ip),
                     app_config_hostname());
            // DHCP may have replaced the first server by the router's, and cleared the others.
            if (s_ntp_server) esp_sntp_setservername(1, s_ntp_server); // switches to the TCP/IP task itself
            notify();
        } else if (id == IP_EVENT_STA_LOST_IP || id == IP_EVENT_ETH_LOST_IP) {
            *(eth ? &s_eth_ip : &s_wifi_ip) = false;
            notify();
        }
    }
}

static void apply_static_ip(esp_netif_t *netif, const app_config_t *c)
{
    if (!c->static_ip) return;
    esp_netif_ip_info_t ip = {.ip.addr = esp_ip4addr_aton(c->ip), .netmask.addr = esp_ip4addr_aton(c->netmask),
                              .gw.addr = esp_ip4addr_aton(c->gateway)};
    esp_netif_dhcpc_stop(netif);
    if (esp_netif_set_ip_info(netif, &ip) != ESP_OK) {
        ESP_LOGE(TAG, "static address rejected, using DHCP");
        esp_netif_dhcpc_start(netif);
        return;
    }
    if (c->dns[0] || c->gateway[0]) {
        esp_netif_dns_info_t dns = {.ip.type = ESP_IPADDR_TYPE_V4};
        dns.ip.u_addr.ip4.addr = esp_ip4addr_aton(c->dns[0] ? c->dns : c->gateway);
        esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns);
    }
}

static esp_err_t start_wifi(const app_config_t *c)
{
    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "wifi init");
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    wifi_config_t w = {0};
    if (c->wifi_ssid[0]) {
        s_wifi = esp_netif_create_default_wifi_sta();
        esp_netif_set_hostname(s_wifi, app_config_hostname());
        // One address cannot be on both: a static one belongs to Wi-Fi if that is configured, else to Ethernet.
        apply_static_ip(s_wifi, c);
        memcpy(w.sta.ssid, c->wifi_ssid, strnlen(c->wifi_ssid, 32));
        strlcpy((char *)w.sta.password, c->wifi_password, sizeof(w.sta.password));
        w.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
        w.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
        w.sta.pmf_cfg.capable = true;
        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");
        ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &w), TAG, "config");
    } else {
        s_ap = esp_netif_create_default_wifi_ap();
        w.ap.ssid_len = snprintf((char *)w.ap.ssid, sizeof(w.ap.ssid), "%s", app_config_hostname());
        w.ap.max_connection = 2;
        w.ap.authmode = WIFI_AUTH_OPEN;
        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_AP), TAG, "mode");
        ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &w), TAG, "config");
        ESP_LOGW(TAG, "no Wi-Fi configured: join \"%s\" and open http://192.168.4.1/", (char *)w.ap.ssid);
    }
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
    esp_wifi_set_ps(WIFI_PS_NONE); // sleeping adds up to 100 ms and drops multicast
    return ESP_OK;
}

#if CONFIG_ONVIFCAM_ETHERNET
static esp_err_t start_ethernet(const app_config_t *c)
{
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = CONFIG_ONVIFCAM_ETH_PHY_ADDR;
    phy_cfg.reset_gpio_num = CONFIG_ONVIFCAM_ETH_PHY_RESET_GPIO;
    const eth_esp32_emac_config_t emac = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac, &mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&phy_cfg);
    const esp_eth_config_t cfg = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t eth = NULL;
    const esp_err_t err = mac && phy ? esp_eth_driver_install(&cfg, &eth) : ESP_ERR_NO_MEM;
    if (err != ESP_OK) {
        if (mac) mac->del(mac);
        if (phy) phy->del(phy);
        return err;
    }
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_ETH();
    base.route_prio = 110; // ahead of Wi-Fi (100)
    const esp_netif_config_t net = {.base = &base, .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH};
    s_eth = esp_netif_new(&net);
    esp_netif_set_hostname(s_eth, app_config_hostname());
    if (!c->wifi_ssid[0]) apply_static_ip(s_eth, c); // see start_wifi()
    ESP_RETURN_ON_ERROR(esp_netif_attach(s_eth, esp_eth_new_netif_glue(eth)), TAG, "attach");
    return esp_eth_start(eth);
}
#endif

static void on_time_sync(struct timeval *tv)
{
    if (!s_time_synced) ESP_LOGI(TAG, "clock set by SNTP");
    s_time_synced = true;
}

bool network_manager_time_valid(void) { return time(NULL) > 1735689600; } // 2025-01-01

void network_manager_set_time(int64_t t)
{
    const struct timeval tv = {.tv_sec = t};
    settimeofday(&tv, NULL);
}

static void watchdog(void *arg)
{
    if (s_offline_since && s_wifi && esp_timer_get_time() - s_offline_since > OFFLINE_RESTART_S * 1000000LL) {
        ESP_LOGE(TAG, "offline for %d s, restarting", OFFLINE_RESTART_S);
        esp_restart();
    }
}

esp_err_t network_manager_start(void)
{
    const app_config_t c = app_config_get();
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "events");
    const esp_timer_create_args_t rt = {.callback = reconnect, .name = "wifi_retry"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&rt, &s_reconnect), TAG, "timer");
    const esp_timer_create_args_t wt = {.callback = watchdog, .name = "net_watchdog"};
    esp_timer_handle_t wd;
    ESP_RETURN_ON_ERROR(esp_timer_create(&wt, &wd), TAG, "timer");
    esp_timer_start_periodic(wd, 10 * 1000000);
    s_offline_since = esp_timer_get_time();

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG(c.ntp_server[0] ? c.ntp_server : "pool.ntp.org");
    sntp.server_from_dhcp = true; // works without internet if the router serves time
    sntp.wait_for_sync = false;
    sntp.sync_cb = on_time_sync;
    s_ntp_server = strdup(sntp.servers[0]);
    ESP_RETURN_ON_ERROR(esp_netif_sntp_init(&sntp), TAG, "sntp");

#if CONFIG_ONVIFCAM_ETHERNET
    const esp_err_t err = start_ethernet(&c);
    if (err != ESP_OK) ESP_LOGW(TAG, "no Ethernet: %s", esp_err_to_name(err));
#endif
    ESP_RETURN_ON_ERROR(start_wifi(&c), TAG, "wifi");

    ESP_RETURN_ON_ERROR(mdns_init(), TAG, "mdns");
    mdns_hostname_set(app_config_hostname());
    mdns_instance_name_set(c.camera_name);
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    mdns_service_add(NULL, "_rtsp", "_tcp", 554, NULL, 0);
    s_started = true;
    return ESP_OK;
}

static void ip_string(esp_netif_t *n, char out[16])
{
    esp_netif_ip_info_t ip = {0};
    out[0] = 0;
    if (n && esp_netif_get_ip_info(n, &ip) == ESP_OK && ip.ip.addr) esp_ip4addr_ntoa(&ip.ip, out, 16);
}

void network_manager_get_status(network_status_t *o)
{
    *o = (network_status_t){.setup_ap = s_ap != NULL, .online = s_wifi_ip || s_eth_ip, .wifi_connected = s_wifi_up,
                            .eth_link = s_eth_link, .wifi_disconnects = s_disconnects, .time_synced = s_time_synced};
    if (s_wifi_ip) ip_string(s_wifi, o->wifi_ip);
    if (s_eth_ip) ip_string(s_eth, o->eth_ip);
    if (s_ap) ip_string(s_ap, o->ip);
    if (s_wifi_ip) strcpy(o->ip, o->wifi_ip);
    if (s_eth_ip) strcpy(o->ip, o->eth_ip);
    strcpy(o->interface, s_eth_ip ? "eth" : s_wifi_ip ? "wifi" : s_ap ? "ap" : "");
    uint8_t m[6];
    if (s_wifi && esp_netif_get_mac(s_wifi, m) == ESP_OK) snprintf(o->wifi_mac, sizeof(o->wifi_mac), MACSTR, MAC2STR(m));
    if (s_eth && esp_netif_get_mac(s_eth, m) == ESP_OK) snprintf(o->eth_mac, sizeof(o->eth_mac), MACSTR, MAC2STR(m));
    wifi_ap_record_t ap;
    if (s_wifi_up && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        o->rssi = ap.rssi;
        o->wifi_channel = ap.primary;
    }
}

// Without an event from the Wi-Fi chip nothing else would notice that it no longer works.
void network_manager_check(void)
{
    static int failures;
    wifi_ap_record_t ap;
    failures = s_wifi_up && esp_wifi_sta_get_ap_info(&ap) != ESP_OK ? failures + 1 : 0;
    if (failures >= 5 && !s_eth_ip) {
        ESP_LOGE(TAG, "the Wi-Fi chip does not answer, restarting");
        esp_restart();
    }
}

esp_err_t network_manager_add_listener(network_listener_t l)
{
    for (int i = 0; i < 4; i++)
        if (!s_listeners[i]) {
            s_listeners[i] = l;
            if (s_wifi_ip || s_eth_ip) l(true);
            return ESP_OK;
        }
    return ESP_ERR_NO_MEM;
}

int network_manager_active_netifs(esp_netif_t *out[], int max)
{
    int n = 0;
    if (s_eth_ip && n < max) out[n++] = s_eth;
    if (s_wifi_ip && n < max) out[n++] = s_wifi;
    if (s_ap && n < max) out[n++] = s_ap;
    return n;
}

bool network_manager_address_for(uint32_t client, char out[16])
{
    esp_netif_t *n[3];
    const int count = network_manager_active_netifs(n, 3);
    for (int i = 0; i < count; i++) {
        esp_netif_ip_info_t ip;
        if (esp_netif_get_ip_info(n[i], &ip) == ESP_OK && ((ip.ip.addr ^ client) & ip.netmask.addr) == 0) {
            ip_string(n[i], out);
            return true;
        }
    }
    if (count) ip_string(n[0], out);
    return count > 0;
}

void network_manager_drop_wifi(void) { esp_wifi_disconnect(); }
