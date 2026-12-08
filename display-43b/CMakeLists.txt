cmake_minimum_required(VERSION 3.16)

# Calendar display for the Waveshare ESP32-S3-Touch-LCD-4.3B, fed over Bluetooth
# by the "Send to display" page or desktop/send_to_display.py (see README.md).
set(PROJECT_VER "1.0")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(COMMAND ${GIT_EXECUTABLE} describe --always --dirty --abbrev=7 WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                    OUTPUT_VARIABLE _hash OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(_hash)
        set(PROJECT_VER "1.0-${_hash}")
    endif()
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Lets LVGL find main/lv_assert_restart.h (its assert handler).
idf_build_set_property(COMPILE_OPTIONS "-I${CMAKE_SOURCE_DIR}/main" APPEND)
project(calendar_display_43b)
