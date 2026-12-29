idf_component_register(SRCS "main.c" "board_patterns.c" "board_status.c" "factory_reset.c" "ble_pipe.c" "ble_bridge.c" "aioc_usb.c" "usb_descriptors.c" "usb_resources.c" "uvk1_cdc.c" "cloudsat_bridge.c" "app_config.c" "network_settings.c" "network_address.c" "app_auth.c" "app_jobs.c" "network_manager.c" "management.c" "preserved_data.c"
 INCLUDE_DIRS "." "../.pio/generated"
 REQUIRES bt usb esp_timer driver esp_driver_rmt esp_driver_gpio esp_system spi_flash esp_wifi esp_event esp_netif esp_http_server json nvs_flash mbedtls app_update)
