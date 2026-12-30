idf_component_register(SRCS http_server.c auth.c INCLUDE_DIRS include PRIV_INCLUDE_DIRS . REQUIRES esp_http_server PRIV_REQUIRES app_config mbedtls lwip esp_timer)
