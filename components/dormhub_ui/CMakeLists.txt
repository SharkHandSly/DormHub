idf_component_register(
    SRCS "startup_page.cpp"
         "fonts/dormhub_zh_10.c"
         "fonts/dormhub_zh_16.c"
         "fonts/dormhub_zh_24.c"
         "fonts/title_fallback.c"
    INCLUDE_DIRS "include"
    REQUIRES lvgl ui_port
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>
    -Wall
    -Wextra
    -Werror=return-type
)
