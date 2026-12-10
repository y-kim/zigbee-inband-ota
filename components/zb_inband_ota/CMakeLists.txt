idf_component_register(SRCS "zb_inband_ota.c" "zb_scan.c"
                       INCLUDE_DIRS "include"
                       REQUIRES espressif__esp-zigbee-lib esp_partition esp_timer)
