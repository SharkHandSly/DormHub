idf_component_register(
    SRCS "lvgl_bsp.cpp"
    INCLUDE_DIRS "."
    REQUIRES board_display lvgl esp_timer
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17
    -Wall
    -Wextra
    -Werror=return-type
)
