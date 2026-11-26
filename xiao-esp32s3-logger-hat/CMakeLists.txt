# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

# Wendy Lite: the configuration of the device (sdkconfig.defaults.wendy), then the app's own defaults, which win.
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults.wendy;sdkconfig.defaults")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Only build main and its dependencies. Including every local SDK component
# enables WASM Kconfig options even when native firmware disables WASM support.
idf_build_set_property(MINIMAL_BUILD ON)

if(NOT IDF_TARGET STREQUAL "esp32s3")
    message(FATAL_ERROR
        "This project requires the XIAO ESP32S3 (esp32s3), but IDF_TARGET is '${IDF_TARGET}'. "
        "Run 'idf.py set-target esp32s3' before building.")
endif()

project(xiao-esp32s3-logger-hat)
