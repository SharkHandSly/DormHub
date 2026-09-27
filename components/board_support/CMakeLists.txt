idf_component_register(
    SRCS "board.cpp" "shtc3.cpp"
    INCLUDE_DIRS "include"
    REQUIRES dormhub_core driver esp_adc esp_driver_i2c esp_timer fatfs sdmmc
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17 -Wall -Wextra -Werror=return-type
)
