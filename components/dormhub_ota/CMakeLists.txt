idf_component_register(
    SRCS "ota.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_update board_support dormhub_domain esp_app_format esp_partition mbedtls
)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type
    -Wframe-larger-than=8192 -Werror=frame-larger-than=8192)
