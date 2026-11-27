# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS device ui storage protocol)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(project)

# 开机 Logo 序列帧 blob(48 帧 480x480 JPEG + 偏移表头),符号 _binary_bootlogo_bin_start/end
target_add_binary_data(${PROJECT_NAME}.elf "ui/boot_anim/bootlogo.bin" BINARY)
