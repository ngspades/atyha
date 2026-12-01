# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
cmake_minimum_required(VERSION 3.16)
project(atyha VERSION 1.0.0 LANGUAGES C)

set(ATYHA_TOP_LEVEL OFF)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(ATYHA_TOP_LEVEL ON)
endif()

option(ATYHA_TESTS "Build the tests (ctest)" ${ATYHA_TOP_LEVEL})
option(ATYHA_CURL "Build the libcurl WebSocket backend (atyha_curl)" ON)
option(ATYHA_EXAMPLES "Build examples/echo (fetches libdatachannel)" OFF)
option(ATYHA_WITH_LIBDATACHANNEL "Build the libdatachannel WebSocket backend (atyha_libdatachannel)" ${ATYHA_EXAMPLES})
set(ATYHA_VECTORS "${CMAKE_CURRENT_SOURCE_DIR}/../vectors/atyha-v1.json" CACHE FILEPATH "The protocol's test vectors")

if(NOT CMAKE_C_STANDARD)
    set(CMAKE_C_STANDARD 99)
    set(CMAKE_C_STANDARD_REQUIRED ON)
endif()

include(cmake/deps.cmake)

# ---- the library: codes, CPace, keys, sealing, messages, the host and joiner
# state machines, the in-memory bus and the Nostr relay pool (no I/O of its
# own: WebSocket backends do it)
add_library(atyha STATIC
    src/util.c
    src/json.c
    src/crypto.c
    src/message.c
    src/session.c
    src/membus.c
    src/nostr.c
    src/pow.c
    src/directory.c
)
if(EMSCRIPTEN)
    target_sources(atyha PRIVATE src/ws_emscripten.c)
endif()
target_include_directories(atyha PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(atyha PUBLIC atyha::sodium PRIVATE atyha::secp256k1)
if(MSVC)
    target_compile_definitions(atyha PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(atyha PRIVATE /W3)
else()
    target_compile_options(atyha PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()
add_library(atyha::atyha ALIAS atyha)

# ---- the libcurl backend
if(ATYHA_CURL AND NOT EMSCRIPTEN)
    find_package(CURL 8.11 QUIET)
    if(CURL_FOUND)
        add_library(atyha_curl STATIC src/ws_curl.c)
        target_link_libraries(atyha_curl PUBLIC atyha CURL::libcurl)
        if(NOT MSVC)
            target_compile_options(atyha_curl PRIVATE -Wall -Wextra -Wno-unused-parameter)
        endif()
        add_library(atyha::curl ALIAS atyha_curl)
        message(STATUS "atyha: libcurl ${CURL_VERSION_STRING} backend")
    else()
        message(WARNING "atyha: no libcurl 8.11+ found, atyha_curl not built "
                        "(macOS: -DCMAKE_PREFIX_PATH=$(brew --prefix curl))")
    endif()
endif()

# ---- tests
if(ATYHA_TESTS)
    enable_testing()
    add_executable(test_vectors tests/test_vectors.c)
    target_link_libraries(test_vectors PRIVATE atyha)
    target_include_directories(test_vectors PRIVATE src)
    add_test(NAME vectors COMMAND test_vectors "${ATYHA_VECTORS}")

    add_executable(test_session tests/test_session.c)
    target_link_libraries(test_session PRIVATE atyha)
    add_test(NAME session COMMAND test_session)

    add_executable(test_nostr tests/test_nostr.c)
    target_link_libraries(test_nostr PRIVATE atyha atyha::secp256k1)
    target_include_directories(test_nostr PRIVATE src)
    add_test(NAME nostr COMMAND test_nostr)

    add_executable(test_directory tests/test_directory.c)
    target_link_libraries(test_directory PRIVATE atyha)
    target_include_directories(test_directory PRIVATE src)
    add_test(NAME directory COMMAND test_directory "${ATYHA_VECTORS}")
endif()

# ---- the libdatachannel backend: the parent project's `datachannel` target
# (built with NO_WEBSOCKET OFF), else the one fetched for the example
if(ATYHA_WITH_LIBDATACHANNEL AND NOT EMSCRIPTEN)
    if(NOT TARGET atyha::datachannel)
        if(TARGET datachannel)
            add_library(atyha::datachannel INTERFACE IMPORTED)
            target_link_libraries(atyha::datachannel INTERFACE datachannel)
        elseif(TARGET datachannel-static)
            add_library(atyha::datachannel INTERFACE IMPORTED)
            target_link_libraries(atyha::datachannel INTERFACE datachannel-static)
        elseif(ATYHA_EXAMPLES)
            include(cmake/libdatachannel.cmake)
        endif()
    endif()
    if(TARGET atyha::datachannel)
        add_library(atyha_libdatachannel STATIC src/ws_libdatachannel.c)
        target_link_libraries(atyha_libdatachannel PUBLIC atyha atyha::datachannel)
        if(NOT WIN32)
            find_package(Threads REQUIRED)
            target_link_libraries(atyha_libdatachannel PUBLIC Threads::Threads)
        endif()
        if(NOT MSVC)
            target_compile_options(atyha_libdatachannel PRIVATE -Wall -Wextra -Wno-unused-parameter)
        endif()
        add_library(atyha::libdatachannel ALIAS atyha_libdatachannel)
    else()
        message(WARNING "atyha: no `datachannel` target, atyha_libdatachannel not built")
    endif()
endif()

# ---- the echo example (libdatachannel for WebRTC; WebSocket by libdatachannel or libcurl)
if(ATYHA_EXAMPLES AND TARGET atyha_libdatachannel)
    add_executable(echo examples/echo.c)
    target_link_libraries(echo PRIVATE atyha_libdatachannel)
    if(TARGET atyha_curl)
        target_link_libraries(echo PRIVATE atyha_curl)
        target_compile_definitions(echo PRIVATE ATYHA_ECHO_CURL)
    endif()
endif()
