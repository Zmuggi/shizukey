idf_component_register(SRCS main.c settings.c status.c keystore.c wifi.c discovery.c starter.c web.c led.c board.c
                       INCLUDE_DIRS .
                       EMBED_FILES web/index.html
                       PRIV_REQUIRES adb nvs_flash esp_wifi esp_netif esp_event esp_http_server esp_timer
                                     esp_app_format esp_driver_gpio lwip esp_hw_support)
