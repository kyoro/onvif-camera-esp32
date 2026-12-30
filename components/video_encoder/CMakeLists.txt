idf_component_register(SRCS jpeg_to_yuv.c h264_encoder.c INCLUDE_DIRS include REQUIRES frame_pool PRIV_REQUIRES hal esp_driver_jpeg esp_h264 rtp_h264)
