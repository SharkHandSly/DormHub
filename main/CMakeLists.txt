idf_component_register(
    SRCS "app_main.cpp"
    INCLUDE_DIRS "."
    REQUIRES board_support dormhub_core dormhub_domain dormhub_system dormhub_ui
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17
    -Wall
    -Wextra
    -Werror=return-type
)
