idf_component_register(SRCS jpeg_to_yuv.c h264_encoder.c encoder_memory.c INCLUDE_DIRS include REQUIRES frame_pool PRIV_REQUIRES hal esp_driver_jpeg esp_h264 esp_mm rtp_h264 WHOLE_ARCHIVE)
# encoder_memory.c explains why
foreach(f aligned_malloc aligned_calloc malloc_prefer calloc_prefer)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_h264_${f}")
endforeach()
