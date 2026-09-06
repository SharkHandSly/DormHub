idf_component_register(
    SRCS "model.cpp"
    INCLUDE_DIRS "include"
    REQUIRES nvs_flash esp_system freertos
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17 -Wall -Wextra -Werror=return-type
    -Wframe-larger-than=8192 -Werror=frame-larger-than=8192
)
