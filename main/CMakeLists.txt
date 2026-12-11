idf_component_register(SRCS "display.c" "myspi.c"
                    PRIV_REQUIRES esp_lcd esp_timer esp_rom esp_driver_gpio esp_driver_spi #ESP_WIFI class and also non volatile storage
                    INCLUDE_DIRS ".")
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error)

