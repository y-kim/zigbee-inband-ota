idf_component_register(SRCS "app_main.c" "web.c"
                       INCLUDE_DIRS "."
                       EMBED_TXTFILES "index.html"
                       REQUIRES zb_inband_ota espressif__esp-zigbee-lib
                                nvs_flash esp_partition app_update
                                esp_wifi esp_event esp_netif esp_http_server)
