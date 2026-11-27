idf_component_register(SRCS "camera.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_cam_sensor
                                esp_sccb_intf
                                esp_driver_i2c
                                esp_driver_gpio
                                esp_hw_support
                                esp_driver_cam
                                esp_driver_isp
                                esp_mm
                                esp_timer)
