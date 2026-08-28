idf_component_register(
    SRCS "ota.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_update board_support esp_app_format esp_partition
)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type)
