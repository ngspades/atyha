# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# The atyha GDExtension: AtyhaHost, AtyhaJoiner, Atyha (signalling only).
# Builds example/addons/atyha/bin/libatyha.<platform>.<target>.<arch>.<ext>.
#
#   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
#         -DCMAKE_PREFIX_PATH="$(brew --prefix curl);$(brew --prefix)"
#   cmake --build build
cmake_minimum_required(VERSION 3.17)
project(atyha_godot VERSION 1.0.0 LANGUAGES C CXX)

include(FetchContent)

# ---- godot-cpp, pinned: 10.0.0-stable (2026-09-15), which carries the API
# of Godot 4.3 to 4.7. The extension is built against the 4.3 API so the same
# binary loads in 4.3+ (tested on 4.7.2). -DGODOTCPP_API_VERSION=4.7 to use
# the newest API; -DFETCHCONTENT_SOURCE_DIR_GODOT-CPP=/path for a local copy.
set(ATYHA_GODOTCPP_TAG "10.0.0-stable")
set(ATYHA_GODOTCPP_COMMIT "507ed9d840c01a3c5b2a39af8bb4000bfac30bf5")
set(GODOTCPP_DEFAULT_API_VERSION "4.3")
FetchContent_Declare(
    godot-cpp
    GIT_REPOSITORY https://github.com/godotengine/godot-cpp.git
    GIT_TAG ${ATYHA_GODOTCPP_COMMIT} # ${ATYHA_GODOTCPP_TAG}
)
FetchContent_MakeAvailable(godot-cpp)

# ---- the C library, without its tests and examples. libsodium is linked
# statically when a static one exists (Homebrew and apt ship libsodium.a), so
# the extension does not need it at run time; libcurl stays a shared library.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
option(ATYHA_GODOT_STATIC_SODIUM "Link libsodium statically" ON)
if(ATYHA_GODOT_STATIC_SODIUM AND NOT TARGET atyha::sodium AND NOT SODIUM_ROOT)
    find_path(ATYHA_SODIUM_INCLUDE sodium.h)
    find_library(ATYHA_SODIUM_STATIC NAMES libsodium.a sodium.lib libsodium.lib)
    if(ATYHA_SODIUM_INCLUDE AND ATYHA_SODIUM_STATIC)
        add_library(atyha::sodium INTERFACE IMPORTED)
        set_target_properties(atyha::sodium PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES "${ATYHA_SODIUM_INCLUDE}"
            INTERFACE_LINK_LIBRARIES "${ATYHA_SODIUM_STATIC}"
            INTERFACE_COMPILE_DEFINITIONS SODIUM_STATIC)
        message(STATUS "atyha-godot: static libsodium ${ATYHA_SODIUM_STATIC}")
    endif()
endif()
set(ATYHA_TESTS OFF CACHE BOOL "" FORCE)
set(ATYHA_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ATYHA_WITH_LIBDATACHANNEL OFF CACHE BOOL "" FORCE)
set(ATYHA_CURL ON CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../c atyha-c)
if(NOT TARGET atyha_curl)
    message(FATAL_ERROR "atyha-godot needs libcurl 8.11+ with WebSocket support "
                        "(macOS: -DCMAKE_PREFIX_PATH=\"$(brew --prefix curl);$(brew --prefix)\")")
endif()

# ---- the extension
add_library(atyha_godot SHARED src/register_types.cpp src/atyha_godot.cpp src/atyha_godot.h)
target_link_libraries(atyha_godot PRIVATE godot-cpp atyha_curl atyha)
get_target_property(GODOTCPP_SUFFIX godot-cpp GODOTCPP_SUFFIX)
set(ATYHA_GODOT_OUT "${CMAKE_CURRENT_SOURCE_DIR}/example/addons/atyha/bin" CACHE PATH "Where the library is written")
set_target_properties(atyha_godot PROPERTIES
    CXX_STANDARD 17
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    POSITION_INDEPENDENT_CODE ON
    BUILD_RPATH_USE_ORIGIN ON
    LIBRARY_OUTPUT_DIRECTORY "$<1:${ATYHA_GODOT_OUT}>"
    RUNTIME_OUTPUT_DIRECTORY "$<1:${ATYHA_GODOT_OUT}>"
    PREFIX "lib"
    OUTPUT_NAME "atyha${GODOTCPP_SUFFIX}"
)
