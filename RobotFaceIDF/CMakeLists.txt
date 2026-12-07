cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# -O2 下 esp-modbus（arduino-esp32 帶進來的，沒用到）會出 stringop-truncation 警告並被 -Werror 當成錯誤
idf_build_set_property(COMPILE_OPTIONS "-Wno-error=stringop-truncation" APPEND)
project(RobotFace)
