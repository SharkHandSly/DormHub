cmake_minimum_required(VERSION 3.16)
project(dormhub_font_tests C CXX)
# The vendored ESP-IDF LVGL package omits desktop install templates. Compile
# its actual C sources directly with an isolated host configuration.
file(GLOB_RECURSE LVGL_SOURCES ../../components/lvgl/src/*.c)
add_library(lvgl STATIC ${LVGL_SOURCES})
target_include_directories(lvgl PUBLIC ../../components/lvgl)
target_compile_definitions(lvgl PUBLIC LV_CONF_PATH="${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" LV_KCONFIG_IGNORE)
add_executable(font_test font_test.c
    ../../components/dormhub_ui/fonts/dormhub_zh_10.c
    ../../components/dormhub_ui/fonts/dormhub_zh_16.c
    ../../components/dormhub_ui/fonts/dormhub_zh_24.c
    ../../components/dormhub_ui/fonts/title_fallback.c)
target_link_libraries(font_test PRIVATE lvgl m)
target_compile_options(font_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
add_executable(ui_preview ui_preview.cpp ../../components/dormhub_ui/startup_page.cpp
    ../../components/dormhub_ui/fonts/dormhub_zh_10.c
    ../../components/dormhub_ui/fonts/dormhub_zh_16.c
    ../../components/dormhub_ui/fonts/dormhub_zh_24.c
    ../../components/dormhub_ui/fonts/title_fallback.c)
target_include_directories(ui_preview PRIVATE stubs ../../components/dormhub_ui/include)
target_link_libraries(ui_preview PRIVATE lvgl m)
target_compile_options(ui_preview PRIVATE -Wall -Wextra -Werror -UNDEBUG)
