# =============================================================================
# TuxRTProvider.cmake — Contrato de proveedor TuxRT (publicar y consumir)
# =============================================================================
# Módulo reutilizable para PUBLICAR y CONSUMIR proveedores del ecosistema TuxRT.
# El contrato C vive en `tuxrt_provider.h` (símbolo `tuxrt_provider_descriptor`).
#
#   PROVEEDOR:
#       include(TuxRTProvider.cmake)
#       tuxrt_provide(<target> NAME <n> VERSION <v> [CAPABILITIES <csv>])
#
#   CONSUMIDOR:
#       tuxrt_require_provider(<Name> SONAME <so> [VERSION <v>])
#       tuxrt_find_provider(<Name> [REQUIRED])
#
# El enlace real es DINÁMICO (dlopen): la dependencia es UNIDIRECCIONAL
# (consumidor -> proveedor) y su ausencia nunca rompe el proceso.
# =============================================================================

if(TOUCHRT_PROVIDER_CMAKE_INCLUDED)
    return()
endif()
set(TOUCHRT_PROVIDER_CMAKE_INCLUDED TRUE)

# --------------------------------------------------------------------------
# Localización del contrato C `tuxrt_provider.h`
# --------------------------------------------------------------------------
# El descriptor de proveedor se genera contra el contrato del ecosistema. Se
# buscan candidatos relativos a este módulo y a la raíz del ecosistema; sólo se
# acepta un contrato COMPLETO (el que declara `TUXRT_PROVIDER_ABI_VERSION`).
set(TUXRT_PROVIDER_INCLUDE_DIR "" CACHE PATH
    "Directorio con tuxrt_provider.h (contrato de proveedor TuxRT)")

if(NOT TUXRT_PROVIDER_INCLUDE_DIR)
    get_filename_component(_tuxrt_mod_dir "${CMAKE_CURRENT_LIST_DIR}" ABSOLUTE)
    file(GLOB _tuxrt_provider_candidates
        "${_tuxrt_mod_dir}/../sdk/include"
        "${_tuxrt_mod_dir}/../include"
        "${_tuxrt_mod_dir}/../../sdk/include"
        "${_tuxrt_mod_dir}/../../*/sdk/include"
        "${_tuxrt_mod_dir}/../../*/include"
        "/usr/local/include"
        "/usr/include")
    foreach(_cand ${_tuxrt_provider_candidates})
        if(EXISTS "${_cand}/tuxrt_provider.h")
            file(READ "${_cand}/tuxrt_provider.h" _tuxrt_provider_hdr)
            if(_tuxrt_provider_hdr MATCHES "TUXRT_PROVIDER_ABI_VERSION")
                set(TUXRT_PROVIDER_INCLUDE_DIR "${_cand}" CACHE PATH
                    "Directorio con tuxrt_provider.h (contrato de proveedor TuxRT)" FORCE)
                break()
            endif()
        endif()
    endforeach()
endif()

# --------------------------------------------------------------------------
# tuxrt_provide(<target> NAME <n> VERSION <v> [CAPABILITIES <csv>])
# --------------------------------------------------------------------------
# Genera y compila en <target> el descriptor del proveedor, exportándolo con
# visibilidad por defecto (compatible con -fvisibility=hidden). Si el contrato
# `tuxrt_provider.h` no está disponible, se omite con un aviso (no es error):
# el proveedor simplemente no publica descriptor y el consumidor lo detecta.
function(tuxrt_provide target)
    cmake_parse_arguments(ARG "" "NAME;VERSION;CAPABILITIES" "" ${ARGN})

    if(NOT TARGET ${target})
        message(FATAL_ERROR "tuxrt_provide(): el target '${target}' no existe")
    endif()
    if(NOT ARG_NAME OR NOT ARG_VERSION)
        message(FATAL_ERROR "tuxrt_provide(${target}): NAME y VERSION son obligatorios")
    endif()
    if(NOT ARG_CAPABILITIES)
        set(ARG_CAPABILITIES "")
    endif()

    if(NOT TUXRT_PROVIDER_INCLUDE_DIR OR
       NOT EXISTS "${TUXRT_PROVIDER_INCLUDE_DIR}/tuxrt_provider.h")
        message(STATUS "TuxRTProvider: contrato tuxrt_provider.h no localizado; "
                       "descriptor de '${target}' omitido "
                       "(defina -DTUXRT_PROVIDER_INCLUDE_DIR=<dir>)")
        return()
    endif()

    set(_tuxrt_desc "${CMAKE_CURRENT_BINARY_DIR}/tuxrt_provider_descriptor_${target}.c")
    file(WRITE "${_tuxrt_desc}"
"/* Generado por TuxRTProvider.cmake — NO EDITAR.
 * Exporta el descriptor del contrato TuxRT Provider ABI. */
#include <tuxrt_provider.h>

/* El contrato define la estructura y el nombre del símbolo, pero no la macro de
 * exportación. Se aporta aquí un fallback para que el descriptor compile con
 * cualquier versión del header (idempotente si el contrato ya la define). */
#ifndef TUXRT_PROVIDER_EXPORT
#define TUXRT_PROVIDER_EXPORT(n, v, c) __attribute__((visibility(\"default\"), used)) const tuxrt_provider_descriptor_t tuxrt_provider_descriptor = { .name = n, .version = v, .capabilities = c, .soname = \"\", .abi_version = TUXRT_PROVIDER_ABI_VERSION }
#endif

TUXRT_PROVIDER_EXPORT(\"${ARG_NAME}\", \"${ARG_VERSION}\", \"${ARG_CAPABILITIES}\");
")

    target_sources(${target} PRIVATE "${_tuxrt_desc}")
    target_include_directories(${target} PRIVATE "${TUXRT_PROVIDER_INCLUDE_DIR}")

    message(STATUS "TuxRTProvider: '${target}' publica el proveedor "
                   "${ARG_NAME} ${ARG_VERSION} (capacidades: '${ARG_CAPABILITIES}')")
endfunction()

# --------------------------------------------------------------------------
# tuxrt_find_provider — busca un proveedor por nombre de soname o pkg-config
# --------------------------------------------------------------------------
macro(tuxrt_find_provider _name)
    string(TOLOWER "${_name}" _name_lower)
    string(REPLACE "lib" "" _lib_name "${_name_lower}")
    string(REGEX REPLACE "[^a-z0-9]" "" _lib_name "${_lib_name}")

    set(_soname "lib${_lib_name}.so")
    set(_pkg_name "${_lib_name}")

    find_library(${_name}_LIBRARY
        NAMES ${_soname} ${_lib_name}
        PATHS /usr/lib /usr/local/lib /opt/lib
        NO_DEFAULT_PATH
    )

    find_path(${_name}_INCLUDE_DIR
        NAMES tuxrt_provider.h
        PATHS ${CMAKE_SOURCE_DIR}/../sdk/include
              /usr/include /usr/local/include
        NO_DEFAULT_PATH
    )

    if(${_name}_LIBRARY AND ${_name}_INCLUDE_DIR)
        set(${_name}_FOUND TRUE CACHE BOOL "${_name} provider found")
        message(STATUS "Found ${_name}: ${_soname} at ${_name}_LIBRARY")
    else()
        set(${_name}_FOUND FALSE CACHE BOOL "${_name} provider found")
        if(ARGV1 STREQUAL "REQUIRED")
            message(FATAL_ERROR "${_name} provider required but not found.")
        else()
            message(STATUS "WARNING: ${_name} provider not found — runtime loading will be unavailable.")
        endif()
    endif()
endmacro()

# --------------------------------------------------------------------------
# tuxrt_require_provider — declara una dependencia opcional de proveedor
# --------------------------------------------------------------------------
function(tuxrt_require_provider _name)
    cmake_parse_arguments(ARG "" "SONAME;VERSION" "" ${ARGN})

    if(NOT ARG_SONAME)
        # Deriva el soname a partir del nombre.
        string(TOLOWER "${_name}" _derived)
        string(REGEX REPLACE "[^a-z0-9]" "" _derived "${_derived}")
        set(ARG_SONAME "lib${_derived}.so")
    endif()

    if(NOT ARG_VERSION)
        set(ARG_VERSION "0.0.0")
    endif()

    find_library(${_name}_LIBRARY
        NAMES ${ARG_SONAME}
        PATHS /usr/lib /usr/local/lib /opt/lib
        NO_DEFAULT_PATH
    )

    if(${_name}_LIBRARY)
        set(${_name}_LINK_LIBRARIES ${${_name}_LIBRARY} PARENT_SCOPE)
        message(STATUS "Linking against ${_name} (${ARG_SONAME} @ ${ARG_VERSION})")
    else()
        set(${_name}_LINK_LIBRARIES "" PARENT_SCOPE)
        message(STATUS "Provider ${_name} not linked at build time (runtime dlopen expected)")
    endif()
endfunction()
