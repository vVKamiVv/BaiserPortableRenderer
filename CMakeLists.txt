cmake_minimum_required(VERSION 3.20)
project(BaiserPortableRenderer VERSION 0.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Only psprecomp's headers are needed: the backend interface in render.h.
set(BPR_PSPRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/psprecomp" CACHE PATH
    "psprecomp checkout providing include/psprecomp/render.h")
if(NOT EXISTS "${BPR_PSPRECOMP_DIR}/include/psprecomp/render.h")
    message(FATAL_ERROR "psprecomp/render.h not found under ${BPR_PSPRECOMP_DIR}. "
                        "Run `git submodule update --init`, or set BPR_PSPRECOMP_DIR.")
endif()

add_library(baiser_renderer STATIC src/backend.c)
target_include_directories(baiser_renderer PUBLIC include "${BPR_PSPRECOMP_DIR}/include")
if(MSVC)
    target_compile_options(baiser_renderer PRIVATE /W4 /utf-8)
else()
    target_compile_options(baiser_renderer PRIVATE -Wall -Wextra)
endif()

option(BPR_BUILD_TESTS "Build the tests" ON)
if(BPR_BUILD_TESTS)
    enable_testing()
    add_executable(test_backend tests/test_backend.c)
    target_link_libraries(test_backend PRIVATE baiser_renderer)
    if(MSVC)
        target_compile_options(test_backend PRIVATE /utf-8)
    endif()
    add_test(NAME backend COMMAND test_backend)
endif()
