idf_component_register(
    SRCS "environment.cpp"
    INCLUDE_DIRS "include"
    REQUIRES board_support dormhub_core dormhub_storage esp_timer nvs_flash
)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type)
