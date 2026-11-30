# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# libdatachannel for the example and the atyha_libdatachannel backend, when
# the parent project provides none: an installed package when there is one,
# else fetched at a pinned release, DataChannels and WebSocket (no media).
# Defines atyha::datachannel.
enable_language(CXX)
if(TARGET atyha::datachannel)
    return()
endif()

find_package(LibDataChannel CONFIG QUIET)
if(LibDataChannel_FOUND)
    add_library(atyha::datachannel INTERFACE IMPORTED)
    target_link_libraries(atyha::datachannel INTERFACE LibDataChannel::LibDataChannel)
    return()
endif()

include(FetchContent)
set(ATYHA_LIBDATACHANNEL_TAG "v0.24.6")
FetchContent_Declare(
    libdatachannel
    GIT_REPOSITORY https://github.com/paullouisageneau/libdatachannel.git
    GIT_TAG ${ATYHA_LIBDATACHANNEL_TAG}
    GIT_SHALLOW TRUE
    GIT_SUBMODULES deps/plog deps/usrsctp deps/libjuice deps/json
)
set(NO_MEDIA ON CACHE BOOL "" FORCE)
set(NO_WEBSOCKET OFF CACHE BOOL "" FORCE) # the atyha_libdatachannel backend uses it
set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
set(NO_TESTS ON CACHE BOOL "" FORCE)
set(_atyha_shared "${BUILD_SHARED_LIBS}")
set(BUILD_SHARED_LIBS OFF)
FetchContent_MakeAvailable(libdatachannel)
set(BUILD_SHARED_LIBS "${_atyha_shared}")
add_library(atyha::datachannel INTERFACE IMPORTED)
target_link_libraries(atyha::datachannel INTERFACE datachannel-static)
message(STATUS "atyha: libdatachannel ${ATYHA_LIBDATACHANNEL_TAG} (fetched)")
