idf_component_register(
    SRCS "bearing.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_adc
        espressif__led_strip
)
