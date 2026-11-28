idf_component_register(SRCS "ui.c"
                            "ui_input.c"
                            "ui_manager.c"
                            "screens/boot_anim_screen.c"
                            "screens/measure_screen.c"
                            "screens/home_screen.c"
                            "screens/camera_screen.c"
                            "screens/brightness_screen.c"
                       INCLUDE_DIRS "." "screens"
                       REQUIRES esp_lvgl_port
                                lvgl
                                esp_lcd
                                freertos
                                key
                                led
                                oled
                                camera
                                thermo
                                storage
                                protocol
                                esp_timer
                                esp_driver_gpio
                                esp_driver_jpeg
                                esp_mm)
