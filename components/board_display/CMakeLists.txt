idf_component_register(
    SRCS "display_bsp.cpp" "rgb565_to_rlcd.cpp"
    INCLUDE_DIRS "."
    REQUIRES driver esp_lcd esp_timer
)

# Keep only the allocation-free pixel conversion optimized in debug firmware.
set_source_files_properties(rgb565_to_rlcd.cpp PROPERTIES COMPILE_OPTIONS "-O2")

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17
    -Wall
    -Wextra
    -Werror=return-type
)
