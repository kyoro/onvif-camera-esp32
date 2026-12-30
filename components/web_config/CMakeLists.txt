idf_component_register(SRCS web_config.c INCLUDE_DIRS include PRIV_INCLUDE_DIRS . EMBED_TXTFILES index.html
                       PRIV_REQUIRES app_config http_server camera_uvc video_pipeline onvif_events network_manager diagnostics app_update esp_app_format esp_timer json)
