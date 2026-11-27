idf_component_register(SRCS "display.c" "scan.c" "myspi.c"
                    PRIV_REQUIRES esp_wifi nvs_flash esp_lcd #ESP_WIFI class and also non volatile storage
                    INCLUDE_DIRS ".")
