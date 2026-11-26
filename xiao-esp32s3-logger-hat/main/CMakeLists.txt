idf_component_register(SRCS "main.c" "sht40.c"
                    INCLUDE_DIRS "."
                    REQUIRES wendy_core
                    PRIV_REQUIRES esp_driver_i2c esp_driver_gpio)
