idf_component_register(SRCS "app_main.c"
                       INCLUDE_DIRS "."
                       REQUIRES zb_inband_ota espressif__esp-zigbee-lib nvs_flash esp_partition)
