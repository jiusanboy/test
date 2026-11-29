idf_component_register(SRCS "pc_host.c" "pc_host_cdc.c" "pc_host_bulk.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_hw_support
                                esp_timer
                                esp_mm
                                camera
                                espressif__tinyusb)

idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
target_include_directories(${tusb_lib} BEFORE PUBLIC "${CMAKE_CURRENT_LIST_DIR}")

# 组件管理器 3.1 的清单没有 patches 字段。managed_components 不入库。
# 在仓库子目录里直接 git apply 会跳过全部改动并且退出码仍是 0，所以这里用脚本打补丁。
set(_tinyusb_dir "${CMAKE_SOURCE_DIR}/managed_components/espressif__tinyusb")
if(NOT EXISTS "${_tinyusb_dir}/src/portable/synopsys/dwc2/dcd_dwc2.c")
    message(FATAL_ERROR "espressif__tinyusb 还没下载，无法打高速 bulk 补丁")
endif()
idf_build_get_property(_tinyusb_python PYTHON)
execute_process(
    COMMAND "${_tinyusb_python}"
            "${CMAKE_CURRENT_LIST_DIR}/apply_tinyusb_patch.py"
            "${_tinyusb_dir}"
            "${CMAKE_CURRENT_LIST_DIR}/patches/tinyusb_hs_bulk.patch"
    RESULT_VARIABLE _tinyusb_patch_rc
    OUTPUT_VARIABLE _tinyusb_patch_out
    ERROR_VARIABLE _tinyusb_patch_err
)
if(NOT _tinyusb_patch_rc EQUAL 0)
    message(FATAL_ERROR "tinyusb 高速 bulk 补丁失败:\n${_tinyusb_patch_out}\n${_tinyusb_patch_err}")
endif()
message(STATUS "${_tinyusb_patch_out}")
