# cedar: a 2D renderer in C++20 over OpenGL 3.3 core. Two libraries:
#
#   renderer    Primitives, the batcher, fonts, vector art, the backend seam
#      |
#   core        math, colour, rect, styles, UTF-8, the log
#
# core names no GL. renderer keeps GL private behind backend/; cedar_check_layering()
# at the bottom of this file checks both at configure time.

# 3.25 for CMAKE_MSVC_DEBUG_INFORMATION_FORMAT (CMP0141): the Windows preset
# selects /Z7 embedded debug info, which ccache requires to cache MSVC objects.
cmake_minimum_required(VERSION 3.25)

# Refuse Visual Studio's bundled vcpkg. A developer shell (vcvars64, VsDevCmd) sets
# VCPKG_ROOT to it, over your own checkout, and the preset's toolchain follows: no
# binary cache, every port built from source. vcpkg installs the manifest's ports
# inside project(), so the check sits before it. Top-level only: a project pulling
# cedar in through FetchContent runs its own.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND CMAKE_TOOLCHAIN_FILE)
    block(SCOPE_FOR VARIABLES)
        string(REPLACE "\\" "/" toolchain "${CMAKE_TOOLCHAIN_FILE}")
        string(TOLOWER "${toolchain}" toolchain_lower)
        if(toolchain_lower MATCHES "^(.*/microsoft visual studio/.+/vc/vcpkg)(/|$)")
            string(LENGTH "${CMAKE_MATCH_1}" bundled_length)
            string(SUBSTRING "${toolchain}" 0 ${bundled_length} bundled)
            message(FATAL_ERROR
                "CMAKE_TOOLCHAIN_FILE is in Visual Studio's bundled vcpkg (${bundled}); a developer shell sets VCPKG_ROOT to it.\n"
                "Set VCPKG_ROOT to your own vcpkg checkout, then configure with --fresh or delete the build directory.")
        endif()
    endblock()
endif()

project(cedar VERSION 0.1.0 LANGUAGES CXX)

# On for the standalone build, off when a project pulls cedar in through FetchContent.
option(CEDAR_BUILD_TESTS "Build cedar's tests and benchmarks" ${PROJECT_IS_TOP_LEVEL})

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# MSVC enforces C++20 declaration order for designated initializers (C7560);
# the matching error on Clang catches the same portability break locally.
# Feature-detected because AppleClang and GCC don't all know the warning group.
# Directory-scoped: these reach cedar's own targets, not a consumer's.
if(MSVC)
    add_compile_options(/utf-8)
else()
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag("-Werror=reorder-init-list" CEDAR_HAS_WERROR_REORDER_INIT_LIST)
    if(CEDAR_HAS_WERROR_REORDER_INIT_LIST)
        add_compile_options(-Werror=reorder-init-list)
    endif()
endif()

if(PROJECT_IS_TOP_LEVEL)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
    set_property(GLOBAL PROPERTY USE_FOLDERS ON)
endif()

if(CEDAR_BUILD_TESTS)
    include(CTest)
endif()

include(cmake/CedarFloatingPoint.cmake)
include(cmake/CedarLayering.cmake)
include(cmake/CedarTesting.cmake)
include(cmake/CedarBaseShader.cmake)
include(cmake/CedarArt.cmake)

add_subdirectory(libs/core)
add_subdirectory(libs/renderer)

# The layering, at configure time: core links nothing with GL in it, renderer exports
# no GL or GLFW link, and no public renderer header (everything outside backend/gl/,
# the explicit GL opt-in for a host's own passes) reaches a GL, GLES, OpenGL, GLFW or
# glad header (docs/renderer-boundary.md).
function(cedar_check_layering)
    get_target_property(direct cedar_core LINK_LIBRARIES)
    get_target_property(iface cedar_core INTERFACE_LINK_LIBRARIES)
    foreach(dep IN LISTS direct iface)
        if(dep MATCHES "(^|[:<])cedar(_|::)renderer>?$")
            message(FATAL_ERROR "cedar_core links the renderer, the layer above it.")
        endif()
        if(dep MATCHES "(^|[:<])(OpenGL::|GLEW::|glfw>?$)")
            message(FATAL_ERROR "cedar_core must stay GL-free; it links ${dep}.")
        endif()
    endforeach()
    cedar_check_gl_private(cedar_renderer docs/renderer-boundary.md)
    file(GLOB roots LIST_DIRECTORIES true "${PROJECT_SOURCE_DIR}/libs/*")
    cedar_check_public_headers(core "${PROJECT_SOURCE_DIR}/libs/core" "" docs/renderer-boundary.md ${roots})
    cedar_check_public_headers(renderer "${PROJECT_SOURCE_DIR}/libs/renderer" "^cedar/backend/gl/" docs/renderer-boundary.md ${roots})
endfunction()
cedar_check_layering()
