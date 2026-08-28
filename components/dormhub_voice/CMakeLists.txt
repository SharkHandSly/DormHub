idf_component_register(
    SRCS "voice.cpp"
    INCLUDE_DIRS "include"
    REQUIRES dormhub_audio dormhub_core esp-sr
)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++17 -Wall -Wextra -Werror=return-type)
