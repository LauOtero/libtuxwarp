# ============================================================================
# Toolchain de compilación cruzada — Apple/macOS ARM64 (Darwin, Apple Silicon)
# ============================================================================
# Requiere osxcross + SDK de macOS en el host. El compilador y las herramientas
# (ar, ranlib, install_name_tool, ld64) se autodetectan bajo
# ${OSXCROSS_ROOT}/target/bin, y el SDK bajo ${OSXCROSS_ROOT}/target/SDK.
#
# Uso:
#   cmake -S . -B build/apple_arm64 \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain/apple_arm64.cmake \
#         -DOSXCROSS_ROOT=$HOME/osxcross -DCMAKE_BUILD_TYPE=RELEASE
#
# Variables:
#   OSXCROSS_ROOT            raíz de osxcross (def. $ENV{OSXCROSS_ROOT} o ~/osxcross)
#   TUXWARP_APPLE_DEPS_PREFIX  prefijo con dependencias extra compiladas para
#                            Darwin (json-c, ...). Def. ${OSXCROSS_ROOT}/deps/apple_arm64
#
# NOTA: el enlazador se fija explícitamente con -fuse-ld apuntando al ld64 de
# osxcross. Sin esto, clang resuelve el GNU `ld` del host, que aborta con
# "-mllvm: modo de emulación no reconocido" al no entender los argumentos de
# ld64. Fijarlo con -fuse-ld evita depender de que target/bin esté en el PATH.
# ============================================================================

set(CMAKE_SYSTEM_NAME Darwin)
set(CMAKE_SYSTEM_PROCESSOR arm64)

set(TUXWARP_TARGET_ARCH "apple_arm64" CACHE STRING "Arquitectura objetivo" FORCE)

# Raíz de la instalación de osxcross.
if(NOT OSXCROSS_ROOT)
    if(DEFINED ENV{OSXCROSS_ROOT})
        set(OSXCROSS_ROOT "$ENV{OSXCROSS_ROOT}" CACHE PATH "Raíz de la instalación de osxcross" FORCE)
    else()
        set(OSXCROSS_ROOT "$ENV{HOME}/osxcross" CACHE PATH "Raíz de la instalación de osxcross" FORCE)
    endif()
endif()
set(_tuxwarp_apple_bin "${OSXCROSS_ROOT}/target/bin")

# --- Compilador cruzado de C -------------------------------------------------
# Se excluyen los lanzadores `-cmake-*` de osxcross: no son compiladores sino
# scripts que configuran CMake con su propio toolchain y romperían el build.
set(_tuxwarp_apple_cc "")
if(OSXCROSS_ROOT)
    file(GLOB _tuxwarp_apple_cc_candidates "${_tuxwarp_apple_bin}/arm64-apple-darwin*-clang")
    list(FILTER _tuxwarp_apple_cc_candidates EXCLUDE REGEX "-cmake")
    if(_tuxwarp_apple_cc_candidates)
        list(SORT _tuxwarp_apple_cc_candidates)
        list(GET _tuxwarp_apple_cc_candidates -1 _tuxwarp_apple_cc)
    endif()
endif()

if(NOT _tuxwarp_apple_cc)
    message(FATAL_ERROR
        "No se encontró el compilador cruzado de Apple (osxcross) para arm64.\n"
        "Define -DOSXCROSS_ROOT=/ruta/a/osxcross apuntando a una instalación válida.\n"
        "La compilación para macOS no es posible desde un host Linux sin osxcross + SDK de macOS.")
endif()

set(CMAKE_C_COMPILER "${_tuxwarp_apple_cc}")

# Triple completo (p. ej. arm64-apple-darwin20.4) derivado del compilador.
get_filename_component(_tuxwarp_apple_cc_name "${_tuxwarp_apple_cc}" NAME)
string(REGEX REPLACE "-clang$" "" _tuxwarp_apple_triple "${_tuxwarp_apple_cc_name}")

# --- Herramientas binutils de osxcross --------------------------------------
set(CMAKE_AR                "${_tuxwarp_apple_bin}/${_tuxwarp_apple_triple}-ar"                CACHE FILEPATH "ar de osxcross" FORCE)
set(CMAKE_RANLIB            "${_tuxwarp_apple_bin}/${_tuxwarp_apple_triple}-ranlib"            CACHE FILEPATH "ranlib de osxcross" FORCE)
set(CMAKE_INSTALL_NAME_TOOL "${_tuxwarp_apple_bin}/${_tuxwarp_apple_triple}-install_name_tool" CACHE FILEPATH "install_name_tool de osxcross" FORCE)
set(_tuxwarp_apple_ld         "${_tuxwarp_apple_bin}/${_tuxwarp_apple_triple}-ld")

# --- SDK de macOS (osxcross) -------------------------------------------------
set(_tuxwarp_apple_sdk "")
if(OSXCROSS_ROOT)
    file(GLOB _tuxwarp_apple_sdk_candidates "${OSXCROSS_ROOT}/target/SDK/MacOSX*.sdk")
    if(_tuxwarp_apple_sdk_candidates)
        list(SORT _tuxwarp_apple_sdk_candidates)
        list(GET _tuxwarp_apple_sdk_candidates -1 _tuxwarp_apple_sdk)
    endif()
endif()
if(NOT _tuxwarp_apple_sdk)
    message(FATAL_ERROR
        "No se encontró el SDK de macOS bajo ${OSXCROSS_ROOT}/target/SDK (MacOSX*.sdk).\n"
        "Extrae un SDK en ${OSXCROSS_ROOT}/tarballs y recompila osxcross.")
endif()
set(CMAKE_OSX_SYSROOT "${_tuxwarp_apple_sdk}" CACHE PATH "SDK de macOS (osxcross)" FORCE)
set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "" FORCE)

# Apple Silicon exige macOS 11.0 o superior como mínimo de despliegue.
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Mínimo de macOS" FORCE)

# --- Enlazador ld64 de osxcross (evita el GNU ld del host) -------------------
set(_tuxwarp_apple_ld_flag "-fuse-ld=${_tuxwarp_apple_ld}")
string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT    " ${_tuxwarp_apple_ld_flag}")
string(APPEND CMAKE_SHARED_LINKER_FLAGS_INIT " ${_tuxwarp_apple_ld_flag}")
string(APPEND CMAKE_MODULE_LINKER_FLAGS_INIT " ${_tuxwarp_apple_ld_flag}")

# --- Dependencias Darwin extra (json-c, ...) ---------------------------------
# El SDK de macOS aporta libz/libsqlite3/libcurl como stubs .tbd, pero no
# json-c; esas dependencias se compilan aparte y viven en este prefijo.
if(NOT TUXWARP_APPLE_DEPS_PREFIX)
    set(TUXWARP_APPLE_DEPS_PREFIX "${OSXCROSS_ROOT}/deps/${TUXWARP_TARGET_ARCH}"
        CACHE PATH "Dependencias extra compiladas para Darwin")
endif()

set(CMAKE_FIND_ROOT_PATH
    "${CMAKE_OSX_SYSROOT}"
    "${CMAKE_OSX_SYSROOT}/usr"
    "${TUXWARP_APPLE_DEPS_PREFIX}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
