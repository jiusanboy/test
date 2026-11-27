idf_component_register(SRCS "oled.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_lcd_co5300
                                esp_lcd
                                esp_driver_spi
                                esp_driver_gpio
                                freertos
                                heap)
