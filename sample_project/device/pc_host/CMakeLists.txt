idf_component_register(SRCS "pc_host.c" "pc_host_cdc.c" "pc_host_bulk.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_hw_support
                                esp_timer
                                esp_mm
                                heap
                                camera
                                espressif__tinyusb)

idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
target_include_directories(${tusb_lib} BEFORE PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
