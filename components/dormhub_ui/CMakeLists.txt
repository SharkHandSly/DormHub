idf_component_register(
    SRCS "startup_page.cpp"
    INCLUDE_DIRS "include"
    REQUIRES lvgl ui_port
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17
    -Wall
    -Wextra
    -Werror=return-type
)
