# =============================================================================
# libtuxwarp.cmake — módulo CMake del SDK de libtuxwarp (carga por `include`)
# =============================================================================
# Localiza el SDK pre-compilado (include/ + lib/linux-<arch>/) y define el
# target importado `libtuxwarp::libtuxwarp`. Se carga con `include(libtuxwarp)`
# tras añadir este directorio a CMAKE_MODULE_PATH, igual que el patrón del
# proyecto con TuxRTProvider.cmake.
#
# Uso (consumidor):
#   list(APPEND CMAKE_MODULE_PATH "${SDK_ROOT}/share/cmake")
#   include(libtuxwarp)
#   target_link_libraries(mi_app PRIVATE libtuxwarp::libtuxwarp)
#
# Si se desea `find_package(libtuxwarp)`, copie/renombre este archivo a
# `Findlibtuxwarp.cmake` en un directorio de CMAKE_MODULE_PATH.
#
# El contrato de proveedor dinámico (dlopen) vive en TuxRTProvider.cmake, en
# este mismo directorio.
# =============================================================================

if(TARGET libtuxwarp::libtuxwarp)
    return()
endif()

# Raíz del SDK: este módulo está en <sdk>/share/cmake/.
get_filename_component(_tuxwarp_sdk_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(_tuxwarp_inc "${_tuxwarp_sdk_root}/include")

# Selección del directorio de la biblioteca por arquitectura objetivo.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
    set(_tuxwarp_libdir "${_tuxwarp_sdk_root}/lib/linux-arm64")
else()
    set(_tuxwarp_libdir "${_tuxwarp_sdk_root}/lib/linux-x86_64")
endif()

find_library(TUXWARP_LIBRARY
    NAMES tuxwarp
    PATHS "${_tuxwarp_libdir}"
    NO_DEFAULT_PATH)

find_path(TUXWARP_INCLUDE_DIR
    NAMES libtuxwarp/libtuxwarp.h
    PATHS "${_tuxwarp_inc}"
    NO_DEFAULT_PATH)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(libtuxwarp DEFAULT_MSG
    TUXWARP_LIBRARY TUXWARP_INCLUDE_DIR)

if(libtuxwarp_FOUND AND NOT TARGET libtuxwarp::libtuxwarp)
    add_library(libtuxwarp::libtuxwarp SHARED IMPORTED)
    set_target_properties(libtuxwarp::libtuxwarp PROPERTIES
        IMPORTED_LOCATION             "${TUXWARP_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${TUXWARP_INCLUDE_DIR}")
endif()

mark_as_advanced(TUXWARP_LIBRARY TUXWARP_INCLUDE_DIR)
