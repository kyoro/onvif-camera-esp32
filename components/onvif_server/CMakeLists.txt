idf_component_register(SRCS onvif_server.c device_service.c media_service.c event_service.c INCLUDE_DIRS include PRIV_INCLUDE_DIRS .
                       REQUIRES camera_uvc esp_http_server
                       PRIV_REQUIRES app_config http_server xml_lite onvif_events network_manager video_pipeline esp_netif esp_app_format esp_timer lwip json)
