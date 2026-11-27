idf_component_register(SRCS "key.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_driver_gpio
                                freertos)
