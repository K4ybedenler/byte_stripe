cmake_minimum_required(VERSION 3.10)
project(bytestripe_project C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fPIC -Wall -Wextra")

find_path(NBDKIT_INCLUDE_DIR nbdkit-plugin.h)
if(NOT NBDKIT_INCLUDE_DIR)
    message(FATAL_ERROR "nbdkit headers not found")
endif()

add_library(bytestripe_lib SHARED bytestripe_lib.c)
target_include_directories(bytestripe_lib PRIVATE ${NBDKIT_INCLUDE_DIR})
target_compile_definitions(bytestripe_lib PRIVATE _GNU_SOURCE)

add_executable(bytestripe bytestripe.c)
target_include_directories(bytestripe PRIVATE ${NBDKIT_INCLUDE_DIR})
target_compile_definitions(bytestripe PRIVATE _GNU_SOURCE)
