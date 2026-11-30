# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# The two crypto libraries:
#  - libsodium (ristretto255, SHA-2, HMAC, ChaCha20-Poly1305, randomness):
#    an existing target atyha::sodium wins; else pkg-config; else
#    find_library. Emscripten builds point SODIUM_ROOT at a libsodium built
#    with emcc (its include/ and lib/).
#  - bitcoin-core/libsecp256k1 (BIP-340 Schnorr for Nostr events), fetched
#    at a pinned release with the schnorrsig and extrakeys modules.
include(FetchContent)

if(NOT TARGET atyha::sodium)
    set(SODIUM_ROOT "" CACHE PATH "A libsodium installation (include/, lib/) to use")
    if(SODIUM_ROOT)
        find_path(SODIUM_INCLUDE_DIR sodium.h PATHS "${SODIUM_ROOT}/include" NO_DEFAULT_PATH)
        find_library(SODIUM_LIBRARY NAMES sodium libsodium PATHS "${SODIUM_ROOT}/lib" NO_DEFAULT_PATH)
    else()
        find_package(PkgConfig QUIET)
        if(PKG_CONFIG_FOUND)
            pkg_check_modules(PC_SODIUM QUIET libsodium)
        endif()
        find_path(SODIUM_INCLUDE_DIR sodium.h HINTS ${PC_SODIUM_INCLUDE_DIRS})
        find_library(SODIUM_LIBRARY NAMES sodium libsodium HINTS ${PC_SODIUM_LIBRARY_DIRS})
    endif()
    if(NOT SODIUM_INCLUDE_DIR OR NOT SODIUM_LIBRARY)
        message(FATAL_ERROR "atyha: libsodium not found (brew install libsodium / apt install libsodium-dev, "
                            "or -DSODIUM_ROOT=...)")
    endif()
    add_library(atyha::sodium INTERFACE IMPORTED)
    set_target_properties(atyha::sodium PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${SODIUM_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES "${SODIUM_LIBRARY}")
    if(MSVC)
        # a static libsodium on Windows
        set_property(TARGET atyha::sodium APPEND PROPERTY INTERFACE_COMPILE_DEFINITIONS SODIUM_STATIC)
    endif()
    message(STATUS "atyha: libsodium ${SODIUM_LIBRARY}")
endif()

if(NOT TARGET atyha::secp256k1)
    set(ATYHA_SECP256K1_TAG "v0.8.0")
    FetchContent_Declare(
        secp256k1
        GIT_REPOSITORY https://github.com/bitcoin-core/secp256k1.git
        GIT_TAG ${ATYHA_SECP256K1_TAG}
        GIT_SHALLOW TRUE
    )
    set(SECP256K1_ENABLE_MODULE_SCHNORRSIG ON CACHE BOOL "" FORCE)
    set(SECP256K1_ENABLE_MODULE_EXTRAKEYS ON CACHE BOOL "" FORCE)
    set(SECP256K1_ENABLE_MODULE_ECDH OFF CACHE BOOL "" FORCE)
    set(SECP256K1_ENABLE_MODULE_RECOVERY OFF CACHE BOOL "" FORCE)
    set(SECP256K1_ENABLE_MODULE_ELLSWIFT OFF CACHE BOOL "" FORCE)
    set(SECP256K1_ENABLE_MODULE_MUSIG OFF CACHE BOOL "" FORCE)
    set(SECP256K1_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(SECP256K1_BUILD_EXHAUSTIVE_TESTS OFF CACHE BOOL "" FORCE)
    set(SECP256K1_BUILD_BENCHMARK OFF CACHE BOOL "" FORCE)
    set(SECP256K1_BUILD_CTIME_TESTS OFF CACHE BOOL "" FORCE)
    set(SECP256K1_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SECP256K1_INSTALL OFF CACHE BOOL "" FORCE)
    set(_atyha_shared "${BUILD_SHARED_LIBS}")
    set(BUILD_SHARED_LIBS OFF)
    FetchContent_MakeAvailable(secp256k1)
    set(BUILD_SHARED_LIBS "${_atyha_shared}")
    add_library(atyha::secp256k1 INTERFACE IMPORTED)
    target_link_libraries(atyha::secp256k1 INTERFACE secp256k1)
    message(STATUS "atyha: libsecp256k1 ${ATYHA_SECP256K1_TAG} (fetched)")
endif()
