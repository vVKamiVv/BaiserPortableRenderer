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

# The SDL3 platform layer: window, input, audio and the presenter. SDL3 is
# fetched from its official repository at a pinned release and linked statically.
# The library calls psprecomp's psp_display_read and psp_ctrl_set, so a host
# links psprecomp too.
option(BPR_SDL3 "Build the SDL3 window, input, audio and presenter (fetches SDL3)" ON)
if(BPR_SDL3)
    include(FetchContent)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
                              GIT_TAG release-3.4.22 GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(SDL3)
    add_library(baiser_platform STATIC src/platform.c)
    target_include_directories(baiser_platform PUBLIC include "${BPR_PSPRECOMP_DIR}/include")
    target_link_libraries(baiser_platform PUBLIC SDL3::SDL3-static)
    if(MSVC)
        target_compile_options(baiser_platform PRIVATE /W4 /utf-8)
    else()
        target_compile_options(baiser_platform PRIVATE -Wall -Wextra)
    endif()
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
    if(BPR_SDL3)
        add_executable(test_platform tests/test_platform.c)
        target_link_libraries(test_platform PRIVATE baiser_platform)
        add_test(NAME platform COMMAND test_platform)
    endif()
endif()
