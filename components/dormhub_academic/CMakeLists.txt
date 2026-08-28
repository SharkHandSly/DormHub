idf_component_register(
    SRCS "academic.cpp"
    INCLUDE_DIRS "include"
    REQUIRES dormhub_domain
)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type)
