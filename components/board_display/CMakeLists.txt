idf_component_register(
    SRCS "display_bsp.cpp"
    INCLUDE_DIRS "."
    REQUIRES driver esp_lcd esp_timer
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17
    -Wall
    -Wextra
    -Werror=return-type
)
