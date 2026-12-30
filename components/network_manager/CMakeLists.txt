idf_component_register(SRCS network_manager.c INCLUDE_DIRS include REQUIRES esp_netif
                       PRIV_REQUIRES app_config esp_wifi esp_wifi_remote esp_hosted esp_eth esp_event esp_timer mdns lwip)
