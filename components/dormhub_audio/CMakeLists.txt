idf_component_register(
    SRCS "audio.cpp"
    INCLUDE_DIRS "include" "third_party"
    REQUIRES codec_board dormhub_domain board_support esp_codec_dev
)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -std=gnu++17 -Wall -Wextra -Werror=return-type
    -Wframe-larger-than=8192 -Werror=frame-larger-than=8192)
