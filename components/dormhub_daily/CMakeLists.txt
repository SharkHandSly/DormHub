idf_component_register(
    SRCS "daily.cpp"
    INCLUDE_DIRS "include"
    REQUIRES dormhub_core esp_http_client json mbedtls
)

target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type)
