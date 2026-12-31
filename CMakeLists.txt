cmake_minimum_required(VERSION 3.16)
# sdkconfig.secrets (ignored by git) may hold Wi-Fi and camera credentials for development builds.
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults"
                       "${CMAKE_CURRENT_LIST_DIR}/boards/waveshare_esp32_p4_nano/sdkconfig.defaults")
# Person detection, experimental: see examples/person_detector/README.md
if(PERSON_DETECTOR)
    set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/examples/person_detector")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/examples/person_detector/sdkconfig.defaults")
endif()
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.secrets")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.secrets")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
if(PERSON_DETECTOR)
    idf_build_set_property(DEPENDENCIES_LOCK "examples/person_detector/dependencies.lock")
endif()
project(onvif-camera-esp32)
