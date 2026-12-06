cmake_minimum_required(VERSION 3.20)
project(BaiserPortableRenderer VERSION 0.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# psprecomp's headers (render.h, the backend interface). The library calls psprecomp too, so a
# host links psprecomp; the tests stub what they use.
set(BPR_PSPRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/psprecomp" CACHE PATH
    "psprecomp checkout providing include/psprecomp/render.h")
if(NOT EXISTS "${BPR_PSPRECOMP_DIR}/include/psprecomp/render.h")
    message(FATAL_ERROR "psprecomp/render.h not found under ${BPR_PSPRECOMP_DIR}. "
                        "Run `git submodule update --init`, or set BPR_PSPRECOMP_DIR.")
endif()

# Primitives to GPU triangles: plain C, tested without a GPU.
add_library(baiser_prims STATIC src/prims.c src/texpack.c src/frames.c)
target_include_directories(baiser_prims PUBLIC include "${BPR_PSPRECOMP_DIR}/include")
if(MSVC)
    target_compile_options(baiser_prims PRIVATE /W4 /utf-8)
else()
    target_compile_options(baiser_prims PRIVATE -Wall -Wextra)
endif()

# The renderer: the GPU backend and the SDL3 window, input, audio and presenter.
# SDL3 is fetched from its official repository at a pinned release and linked
# statically. The library calls into psprecomp (the software rasterizer, the
# texture decoder, guest memory, the display), so a host links psprecomp too.
option(BPR_SDL3 "Build the GPU backend and the SDL3 platform layer (fetches SDL3)" ON)
if(BPR_SDL3)
    include(FetchContent)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
                              GIT_TAG release-3.4.22 GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(SDL3)
    add_library(baiser STATIC src/platform.c src/backend.c)
    target_include_directories(baiser PUBLIC include "${BPR_PSPRECOMP_DIR}/include" PRIVATE src)
    target_link_libraries(baiser PUBLIC baiser_prims SDL3::SDL3-static)
    if(MSVC)
        target_compile_options(baiser PRIVATE /W4 /utf-8)
    else()
        target_compile_options(baiser PRIVATE -Wall -Wextra)
    endif()
endif()

option(BPR_BUILD_TESTS "Build the tests" ON)
if(BPR_BUILD_TESTS)
    enable_testing()
    add_executable(test_backend tests/test_backend.c)
    target_link_libraries(test_backend PRIVATE baiser_prims)
    if(MSVC)
        target_compile_options(test_backend PRIVATE /utf-8)
    endif()
    add_test(NAME backend COMMAND test_backend)
    add_executable(test_texpack tests/test_texpack.c)
    target_link_libraries(test_texpack PRIVATE baiser_prims)
    add_test(NAME texpack COMMAND test_texpack WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    add_executable(test_frames tests/test_frames.c)
    target_link_libraries(test_frames PRIVATE baiser_prims)
    if(NOT MSVC)
        target_link_libraries(test_frames PRIVATE m)
    endif()
    add_test(NAME frames COMMAND test_frames)
    if(BPR_SDL3)
        add_executable(test_platform tests/test_platform.c src/platform.c)
        target_include_directories(test_platform PRIVATE include src "${BPR_PSPRECOMP_DIR}/include")
        target_link_libraries(test_platform PRIVATE SDL3::SDL3-static)
        add_test(NAME platform COMMAND test_platform)
    endif()
endif()
