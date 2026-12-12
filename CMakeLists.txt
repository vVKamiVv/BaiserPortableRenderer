# SPDX-License-Identifier: MPL-2.0
cmake_minimum_required(VERSION 3.20)
project(BaiserPortableRenderer VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# psprecomp's headers (render.h, the backend interface). The library calls psprecomp too, so a
# host links psprecomp; the tests stub what they use.
set(BPR_PSPRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/psprecomp" CACHE PATH
    "psprecomp checkout providing include/psprecomp/render.h")
if(NOT EXISTS "${BPR_PSPRECOMP_DIR}/include/psprecomp/render.h")
    message(FATAL_ERROR "psprecomp/render.h not found under ${BPR_PSPRECOMP_DIR}. "
                        "Run `git submodule update --init`, or set BPR_PSPRECOMP_DIR.")
endif()

# The GPU's frames match psprecomp's software rasterizer to the bit, so the CPU side has to round
# every multiply and add on its own: GCC and Clang (clang-cl too) fuse a * b + c into one FMA
# where the CPU has it (ARM64, as on Apple silicon), which moves the software's results. MSVC
# doesn't fuse. Applied to BPR's own targets and psprecomp, not to the third-party libraries.
# The flag is worked out here, where C is enabled, and kept for the deferred call below, which
# runs in the top-level directory.
set(_bpr_no_fma "")
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    set(_bpr_no_fma $<IF:$<BOOL:${MSVC}>,/clang:-ffp-contract=off,-ffp-contract=off>)
endif()
set_property(GLOBAL PROPERTY BPR_NO_FMA "${_bpr_no_fma}")
function(bpr_no_fma target)
    get_property(flag GLOBAL PROPERTY BPR_NO_FMA)
    if(flag)
        target_compile_options(${target} PRIVATE ${flag})
    endif()
endfunction()

# Texture-pack images, fetched from their official repositories at pinned versions and
# built from their sources here (their own CMake set options a host project would see):
# miniz (MIT) reads textures.zip and zlib-compressed ZIM images, bcdec (MIT) decodes the
# BC blocks of DDS images, and Basis Universal's transcoder (Apache-2.0) KTX2 images,
# with the zstd decoder it bundles (BSD) for KTX2 and zstd-compressed ZIM images.
include(FetchContent)
# Each pinned to a commit (tags can move); the tag it carries is named beside it.
FetchContent_Declare(miniz GIT_REPOSITORY https://github.com/richgel999/miniz.git
                           GIT_TAG 77d0dce8627735138c51770d1799a1ef48f2117d SOURCE_SUBDIR no-cmake)   # 3.1.2
FetchContent_Declare(bcdec GIT_REPOSITORY https://github.com/iOrange/bcdec.git
                           GIT_TAG 80859ed3b7afb1c527a2a99d70c61457bea72d0c SOURCE_SUBDIR no-cmake)
FetchContent_Declare(basisu GIT_REPOSITORY https://github.com/BinomialLLC/basis_universal.git
                            GIT_TAG 21fb6e242b1e425a7557c5655bb1b475f71933ca SOURCE_SUBDIR no-cmake)   # v2_0_3
FetchContent_MakeAvailable(miniz bcdec basisu)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/miniz_export/miniz_export.h" "#define MINIZ_EXPORT\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/bcdec.c" "#define BCDEC_IMPLEMENTATION\n#include <bcdec.h>\n")
add_library(baiser_deps STATIC "${CMAKE_CURRENT_BINARY_DIR}/bcdec.c"
    "${miniz_SOURCE_DIR}/miniz.c" "${miniz_SOURCE_DIR}/miniz_tdef.c" "${miniz_SOURCE_DIR}/miniz_tinfl.c"
    "${miniz_SOURCE_DIR}/miniz_zip.c"
    "${basisu_SOURCE_DIR}/transcoder/basisu_transcoder.cpp" "${basisu_SOURCE_DIR}/zstd/zstddeclib.c")
target_include_directories(baiser_deps PUBLIC "${miniz_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/miniz_export"
                                              "${basisu_SOURCE_DIR}/transcoder" "${basisu_SOURCE_DIR}/zstd"
                                              "${bcdec_SOURCE_DIR}")
target_compile_definitions(baiser_deps PUBLIC BASISD_SUPPORT_KTX2=1 BASISD_SUPPORT_KTX2_ZSTD=1)
if(MSVC)
    target_compile_options(baiser_deps PRIVATE /W0 /utf-8)
else()
    target_compile_options(baiser_deps PRIVATE -w)
endif()

# Primitives to GPU triangles and texture-pack lookups: no GPU code, tested without a GPU.
add_library(baiser_prims STATIC src/prims.c src/texpack.c src/frames.c src/image.c src/ktx2.cpp src/acoustics.c src/upscale.c)
target_include_directories(baiser_prims PUBLIC include "${BPR_PSPRECOMP_DIR}/include")
target_link_libraries(baiser_prims PRIVATE baiser_deps)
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
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
                              GIT_TAG 4efb4a0d95e8187a77f2574d197e6843e483c5bf)   # release-3.4.22
    FetchContent_MakeAvailable(SDL3)
    add_library(baiser STATIC src/platform.c src/backend.c src/post.c)
    target_include_directories(baiser PUBLIC include "${BPR_PSPRECOMP_DIR}/include" PRIVATE src)
    target_link_libraries(baiser PUBLIC baiser_prims SDL3::SDL3-static)
    if(MSVC)
        target_compile_options(baiser PRIVATE /W4 /utf-8)
    else()
        target_compile_options(baiser PRIVATE -Wall -Wextra)
    endif()
endif()

# An original scene drawn headless and saved frame by frame (demo/bpr_demo.c). It links
# psprecomp's runtime library, built here from BPR_PSPRECOMP_DIR unless the host has one.
option(BPR_BUILD_DEMO "Build bpr_demo" OFF)
if(BPR_BUILD_DEMO AND BPR_SDL3)
    if(NOT TARGET psprecomp)
        add_subdirectory("${BPR_PSPRECOMP_DIR}" psprecomp EXCLUDE_FROM_ALL)
        if(MSVC)
            target_compile_options(psprecomp PRIVATE /utf-8)
        endif()
    endif()
    add_executable(bpr_demo demo/bpr_demo.c)
    target_link_libraries(bpr_demo PRIVATE baiser psprecomp)
    if(MSVC)
        target_compile_options(bpr_demo PRIVATE /W4 /utf-8)
    else()
        target_compile_options(bpr_demo PRIVATE -Wall -Wextra)
        target_link_libraries(bpr_demo PRIVATE m)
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
    target_link_libraries(test_texpack PRIVATE baiser_prims baiser_deps)   # miniz writes its zip
    add_test(NAME texpack COMMAND test_texpack WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    add_executable(test_frames tests/test_frames.c)
    target_link_libraries(test_frames PRIVATE baiser_prims)
    if(NOT MSVC)
        target_link_libraries(test_frames PRIVATE m)
    endif()
    add_test(NAME frames COMMAND test_frames)
    add_executable(test_acoustics tests/test_acoustics.c)
    target_include_directories(test_acoustics PRIVATE src)
    target_link_libraries(test_acoustics PRIVATE baiser_prims)
    if(NOT MSVC)
        target_link_libraries(test_acoustics PRIVATE m)
    endif()
    add_test(NAME acoustics COMMAND test_acoustics)
    add_executable(test_upscale tests/test_upscale.c)
    target_include_directories(test_upscale PRIVATE src)
    target_link_libraries(test_upscale PRIVATE baiser_prims)
    add_test(NAME upscale COMMAND test_upscale)
    if(BPR_SDL3)
        add_executable(test_platform tests/test_platform.c src/platform.c)
        target_include_directories(test_platform PRIVATE include src "${BPR_PSPRECOMP_DIR}/include")
        target_link_libraries(test_platform PRIVATE SDL3::SDL3-static)
        add_test(NAME platform COMMAND test_platform)
    endif()
endif()

foreach(t baiser_prims baiser bpr_demo test_backend test_texpack test_frames test_acoustics test_platform test_upscale)
    if(TARGET ${t})
        bpr_no_fma(${t})
    endif()
endforeach()

# psprecomp, whether built here or by the host before or after BPR: once the whole project is
# configured. An imported, alias or interface target has no sources of its own to build.
function(_bpr_psprecomp_no_fma)
    if(NOT TARGET psprecomp)
        return()
    endif()
    get_target_property(imported psprecomp IMPORTED)
    get_target_property(alias psprecomp ALIASED_TARGET)
    get_target_property(type psprecomp TYPE)
    if(NOT imported AND NOT alias AND NOT type STREQUAL "INTERFACE_LIBRARY")
        bpr_no_fma(psprecomp)
    endif()
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _bpr_psprecomp_no_fma)
