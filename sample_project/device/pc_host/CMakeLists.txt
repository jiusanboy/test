idf_component_register(SRCS "pc_host.c" "pc_host_cdc.c" "pc_host_bulk.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_hw_support
                                esp_timer
                                esp_mm
                                camera
                                espressif__tinyusb)

idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
target_include_directories(${tusb_lib} BEFORE PUBLIC "${CMAKE_CURRENT_LIST_DIR}")

# 组件管理器 3.1 的清单没有 patches 字段。managed_components 不入库，
# 这里在编译前把高速 bulk 补丁打进已下载的 espressif__tinyusb。
set(_tinyusb_dir "${CMAKE_SOURCE_DIR}/managed_components/espressif__tinyusb")
set(_tinyusb_dwc2 "${_tinyusb_dir}/src/portable/synopsys/dwc2/dcd_dwc2.c")
if(NOT EXISTS "${_tinyusb_dwc2}")
    message(FATAL_ERROR "espressif__tinyusb 还没下载，无法打高速 bulk 补丁")
endif()
file(READ "${_tinyusb_dwc2}" _tinyusb_dwc2_src)
if(NOT _tinyusb_dwc2_src MATCHES "DIEPTSIZ.PKTCNT is 10 bits")
    find_package(Git REQUIRED)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" apply --whitespace=nowarn
                "${CMAKE_CURRENT_LIST_DIR}/patches/tinyusb_hs_bulk.patch"
        WORKING_DIRECTORY "${_tinyusb_dir}"
        RESULT_VARIABLE _tinyusb_patch_rc
        ERROR_VARIABLE _tinyusb_patch_err
    )
    if(NOT _tinyusb_patch_rc EQUAL 0)
        message(FATAL_ERROR "tinyusb 高速 bulk 补丁失败:\n${_tinyusb_patch_err}")
    endif()
endif()
