idf_component_register(
    SRCS "platform.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_update esp_system nvs_flash
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17
    -Wall
    -Wextra
    -Werror=return-type
)
