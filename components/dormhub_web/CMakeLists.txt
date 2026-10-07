idf_component_register(
    SRCS "web.cpp" "management.cpp"
    INCLUDE_DIRS "include"
    REQUIRES board_support dormhub_academic dormhub_audio dormhub_player dormhub_core dormhub_daily dormhub_domain dormhub_storage esp_event
             esp_http_server esp_netif esp_wifi json
)
idf_build_get_property(web_python PYTHON)
set(web_html "${CMAKE_CURRENT_SOURCE_DIR}/web/index.html")
set(web_gzip_script "${CMAKE_CURRENT_SOURCE_DIR}/gzip_asset.py")
set(web_gzip "${CMAKE_CURRENT_BINARY_DIR}/index.html.gz")
add_custom_command(
    OUTPUT "${web_gzip}"
    COMMAND "${web_python}" "${web_gzip_script}" "${web_html}" "${web_gzip}"
    DEPENDS "${web_html}" "${web_gzip_script}"
    COMMENT "Compressing the offline management page"
    VERBATIM
)
add_custom_target(dormhub_web_gzip DEPENDS "${web_gzip}")
# ESP-IDF 5.5.1 propagates DEPENDS to its generated assembly command, so even a
# clean parallel build generates the compressed file before embedding it.
target_add_binary_data(${COMPONENT_LIB} "${web_gzip}" BINARY DEPENDS dormhub_web_gzip)

target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type)
