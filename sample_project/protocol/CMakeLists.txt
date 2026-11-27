idf_component_register(SRCS "cdc_protocol.c" "regs.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_timer
                                freertos
                                pc_host
                                camera
                                led
                                storage
                                thermo)
