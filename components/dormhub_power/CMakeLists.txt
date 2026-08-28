idf_component_register(
    SRCS "power.cpp"
    INCLUDE_DIRS "include"
    REQUIRES dormhub_core dormhub_domain dormhub_storage esp_timer
)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type)
