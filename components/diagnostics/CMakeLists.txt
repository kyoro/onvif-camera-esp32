idf_component_register(SRCS diagnostics.c INCLUDE_DIRS include REQUIRES json
                       PRIV_REQUIRES app_config camera_uvc video_pipeline rtsp_server onvif_server onvif_events motion_detector
                                     network_manager esp_driver_tsens esp_app_format app_update esp_timer)
