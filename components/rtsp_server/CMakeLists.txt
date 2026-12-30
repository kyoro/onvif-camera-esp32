idf_component_register(SRCS rtsp_server.c rtsp_parser.c INCLUDE_DIRS include PRIV_INCLUDE_DIRS . PRIV_REQUIRES app_config http_server rtp_h264 video_pipeline lwip mbedtls esp_timer)
