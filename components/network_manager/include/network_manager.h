// SPDX-License-Identifier: Apache-2.0
// Wi-Fi (through the ESP32-C6) and Ethernet behind one interface, with time and name services.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool online;    // some interface has an address
    bool setup_ap;  // no Wi-Fi configured: running the setup access point
    char ip[16];    // of the preferred interface
    char interface[8];
    bool wifi_connected, eth_link;
    char wifi_ip[16], eth_ip[16];
    int8_t rssi;
    uint8_t wifi_channel;
    char wifi_mac[18], eth_mac[18];
    uint32_t wifi_disconnects;
    bool time_synced;
} network_status_t;

// Called when an address appears, changes or goes away. Runs in the event task.
typedef void (*network_listener_t)(bool online);

esp_err_t network_manager_start(void);
void network_manager_get_status(network_status_t *out);
void network_manager_check(void); // once a minute; restarts if the Wi-Fi chip is stuck
esp_err_t network_manager_add_listener(network_listener_t listener);
// Interfaces that are up and have an address. Returns the count.
int network_manager_active_netifs(esp_netif_t *out[], int max);
// The own address a client at this address should use.
bool network_manager_address_for(uint32_t client_ip, char out[16]);
bool network_manager_time_valid(void);
void network_manager_set_time(int64_t unix_seconds);
// Test aid: drops the Wi-Fi link; the normal recovery brings it back.
void network_manager_drop_wifi(void);

#ifdef __cplusplus
}
#endif
