idf_component_register(
    SRCS "player.cpp"
    INCLUDE_DIRS "include"
    REQUIRES board_support dormhub_audio dormhub_storage esp_hw_support nvs_flash
)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type
    -Wframe-larger-than=8192 -Werror=frame-larger-than=8192)
