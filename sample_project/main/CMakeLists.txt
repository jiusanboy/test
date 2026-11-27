idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES camera
                                key
                                led
                                oled
                                pc_host
                                protocol
                                storage
                                thermo
                                ui)
