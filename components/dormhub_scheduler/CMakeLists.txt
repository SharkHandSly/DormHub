idf_component_register(
    SRCS "scheduler.cpp"
    INCLUDE_DIRS "include"
    REQUIRES dormhub_core dormhub_domain dormhub_academic esp_timer
)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type)
