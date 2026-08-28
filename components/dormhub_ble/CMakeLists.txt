idf_component_register(
    SRCS "ble.cpp"
    INCLUDE_DIRS "include"
    REQUIRES bt dormhub_core esp_timer
)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type)
