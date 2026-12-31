idf_component_register(SRCS person_detector.cpp libreyolo26.cpp
                       PRIV_REQUIRES video_pipeline onvif_events http_server json esp_timer nvs_flash
                                     app_config motion_detector esp_driver_gpio
                       EMBED_TXTFILES detections.html
                       WHOLE_ARCHIVE)
# 3.8 MB, so it is fetched instead of being kept in this repository
set(model "libreyolo26n_person_bird_256x192_s8_p4.espdl")
set(file "${CMAKE_BINARY_DIR}/${model}")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    file(DOWNLOAD "https://raw.githubusercontent.com/kyoro/libreyolo26-esp32/06298afc2376e8fc323ff30406c100f8d4776d0f/models/${model}" "${file}"
         EXPECTED_HASH SHA256=99db746559626debb384032d3b0eb976cbf15543214f75640af018a0610fadbe TLS_VERIFY ON)
    # Only the operators this model uses: the firmware shrinks by about 2 MB
    idf_component_get_property(espdl_dir espressif__esp-dl COMPONENT_DIR)
    include("${espdl_dir}/cmake/strip.cmake")
    esp_dl_strip_add("${file}")
    esptool_py_flash_to_partition(flash "model" "${file}")
endif()
