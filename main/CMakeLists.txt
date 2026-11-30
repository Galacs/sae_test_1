idf_component_register(
    SRCS "record_raw_http.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_wifi
        esp_event
        esp_netif
        esp_http_client
        nvs_flash
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_i2s
        esp_timer
        espressif__esp_codec_dev
)
