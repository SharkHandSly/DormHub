idf_component_register(
    SRCS "web.cpp"
    INCLUDE_DIRS "include"
    EMBED_TXTFILES "web/index.html"
    REQUIRES board_support dormhub_audio dormhub_core dormhub_daily dormhub_domain dormhub_storage esp_event
             esp_http_server esp_netif esp_wifi json
)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type)
