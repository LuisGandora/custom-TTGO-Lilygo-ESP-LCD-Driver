idf_component_register(SRCS "display.c" "scan.c" "myspi.c"
                    PRIV_REQUIRES esp_wifi nvs_flash esp_lcd esp_timer esp_rom#ESP_WIFI class and also non volatile storage
                    INCLUDE_DIRS ".")
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error)

