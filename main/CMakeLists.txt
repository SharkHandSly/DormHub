idf_component_register(
    SRCS "app_main.cpp" "time_sync.cpp"
    INCLUDE_DIRS "."
    REQUIRES board_support dormhub_academic dormhub_audio dormhub_ble dormhub_core dormhub_daily dormhub_domain dormhub_environment
             dormhub_focus dormhub_scheduler dormhub_storage dormhub_system dormhub_ui
             dormhub_web dormhub_power dormhub_voice dormhub_ota esp_netif
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17
    -Wall
    -Wextra
    -Werror=return-type
)
