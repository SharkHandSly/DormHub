cmake_minimum_required(VERSION 3.16)

# DormHub is intentionally pinned to the ESP32-S3 board family.
set(IDF_TARGET "esp32s3" CACHE STRING "Target chip")
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(dormhub VERSION 0.1.0)

