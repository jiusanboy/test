idf_component_register(SRCS "storage.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES nvs_flash
                                     camera
                                     led
                                     esp_timer
                                     freertos)
