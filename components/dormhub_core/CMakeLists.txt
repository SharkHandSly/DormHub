idf_component_register(
    SRCS "event_bus.cpp"
    INCLUDE_DIRS "include"
    REQUIRES esp_timer
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17
    -Wall
    -Wextra
    -Werror=return-type
)
