# =============================================================================
# tuxrtd — Daemon de configuración dinámica de máximo rendimiento (TuxedoRT)
#
# Provee dos artefactos:
#   - libtuxrtd.so : cliente de control C-ABI (aísla y revierte el kernel)
#   - tuxrtd       : el daemon (socket de dominio Unix, auto-restauración)
#
# Multiplataforma (Linux / macOS) y multiarquitectura (x86_64, arm64/aarch64,
# riscv64, apple-arm64, apple-x86_64) mediante toolchains en cmake/toolchain/.
#
# Sin dependencias: sólo libc (Linux) / libSystem (macOS).
# =============================================================================
cmake_minimum_required(VERSION 3.16)
project(tuxrtd VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# --- Opciones ---------------------------------------------------------------
option(BUILD_TESTS "Compilar la suite de tests" ON)
option(BUILD_TOOLS "Compilar la herramienta de control tuxrtdctl" ON)
option(ENABLE_LTO  "Habilitar optimización en tiempo de enlace" ON)

# --- Diagnóstico estricto (regla del proyecto) ------------------------------
# Se preserva el estándar -Wall -Wextra -Werror -Wpedantic. No se silencia nada:
# el código del daemon compila limpio sin excepciones.
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-Wall -Wextra -Werror -Wpedantic)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_definitions(DEBUG)
endif()

# --- Rutas ------------------------------------------------------------------
set(TUXRTD_INCLUDE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src)

# Cabeceras públicas instalables.
file(GLOB TUXRTD_PUBLIC_HEADERS
    ${CMAKE_CURRENT_SOURCE_DIR}/include/tuxrtd/*.h)

# --- Backend de plataforma (exactamente uno) --------------------------------
if(APPLE)
    set(TUXRTD_BACKEND ${CMAKE_CURRENT_SOURCE_DIR}/src/backend_macos.c)
else()
    set(TUXRTD_BACKEND ${CMAKE_CURRENT_SOURCE_DIR}/src/backend_linux.c)
endif()

# --- Biblioteca cliente libtuxrtd -------------------------------------------
add_library(tuxrtd_client SHARED
    src/client.c
    src/io.c)

set_target_properties(tuxrtd_client PROPERTIES
    OUTPUT_NAME tuxrtd
    VERSION     ${PROJECT_VERSION}
    SOVERSION   ${PROJECT_VERSION_MAJOR}
    C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

target_compile_definitions(tuxrtd_client PRIVATE BUILDING)
foreach(_dir ${TUXRTD_INCLUDE_DIRS})
    target_include_directories(tuxrtd_client PUBLIC $<BUILD_INTERFACE:${_dir}>)
endforeach()
target_include_directories(tuxrtd_client PUBLIC $<INSTALL_INTERFACE:include>)

# --- Daemon tuxrtd ----------------------------------------------------------
add_executable(tuxrtd_daemon
    src/daemon_main.c
    src/server.c
    src/registry.c
    src/profile.c
    src/discover.c
    src/log.c
    ${TUXRTD_BACKEND})

set_target_properties(tuxrtd_daemon PROPERTIES
    OUTPUT_NAME tuxrtd
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

foreach(_dir ${TUXRTD_INCLUDE_DIRS})
    target_include_directories(tuxrtd_daemon PRIVATE ${_dir})
endforeach()

# --- LTO --------------------------------------------------------------------
set(TUXRTD_LTO_OK FALSE)
if(ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT TUXRTD_IPO_RESULT OUTPUT TUXRTD_IPO_MSG)
    if(TUXRTD_IPO_RESULT)
        set(TUXRTD_LTO_OK TRUE)
        set_property(TARGET tuxrtd_client PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
        set_property(TARGET tuxrtd_daemon PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    else()
        message(STATUS "tuxrtd: LTO no disponible (${TUXRTD_IPO_MSG})")
    endif()
endif()

# --- Herramienta de control tuxrtdctl ---------------------------------------
if(BUILD_TOOLS)
    add_executable(tuxrtdctl tools/tuxrtdctl.c)
    target_link_libraries(tuxrtdctl PRIVATE tuxrtd_client)
    foreach(_dir ${TUXRTD_INCLUDE_DIRS})
        target_include_directories(tuxrtdctl PRIVATE ${_dir})
    endforeach()
    set_target_properties(tuxrtdctl PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    if(TUXRTD_LTO_OK)
        set_property(TARGET tuxrtdctl PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif()
endif()

# --- Tests ------------------------------------------------------------------
if(BUILD_TESTS)
    enable_testing()

    set(TUXRTD_UNIT_TESTS test_proto test_registry test_profile test_discover)
    foreach(_t ${TUXRTD_UNIT_TESTS})
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/${_t}.c")
            add_executable(${_t}
                tests/${_t}.c
                src/registry.c
                src/profile.c
                src/discover.c
                src/log.c)
            foreach(_dir ${TUXRTD_INCLUDE_DIRS})
                target_include_directories(${_t} PRIVATE ${_dir})
            endforeach()
            set_target_properties(${_t} PROPERTIES
                RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
            add_test(NAME ${_t} COMMAND ${_t})
        endif()
    endforeach()

    # Test de integración cliente<->daemon (sin privilegios: el backend degrada).
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_integration.c")
        add_executable(test_integration
            tests/test_integration.c
            src/server.c
            src/registry.c
            src/profile.c
            src/discover.c
            src/log.c
            src/client.c
            src/io.c
            ${TUXRTD_BACKEND})
        foreach(_dir ${TUXRTD_INCLUDE_DIRS})
            target_include_directories(test_integration PRIVATE ${_dir})
        endforeach()
        set_target_properties(test_integration PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
        add_test(NAME test_integration COMMAND test_integration)
    endif()
endif()

# --- Arquitectura de empaquetado --------------------------------------------
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
    set(TUXRTD_PKG_ARCH "aarch64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "riscv64|RISCV64")
    set(TUXRTD_PKG_ARCH "riscv64")
else()
    set(TUXRTD_PKG_ARCH "x86_64")
endif()

# --- Instalación ------------------------------------------------------------
install(TARGETS tuxrtd_client
    EXPORT TuxRTDTargets
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
    INCLUDES DESTINATION include)

install(TARGETS tuxrtd_daemon RUNTIME DESTINATION sbin)

if(BUILD_TOOLS)
    install(TARGETS tuxrtdctl RUNTIME DESTINATION bin)
endif()

install(FILES ${TUXRTD_PUBLIC_HEADERS} DESTINATION include/tuxrtd)

install(EXPORT TuxRTDTargets
    FILE TuxRTDTargets.cmake
    NAMESPACE TuxRTD::
    DESTINATION lib/cmake/TuxRTD)

# Configuración de servicios (systemd en Linux, launchd en macOS).
if(APPLE)
    install(FILES launchd/com.tuxedort.tuxrtd.plist
        DESTINATION share/tuxrtd/launchd)
else()
    install(FILES systemd/tuxrtd.service
        DESTINATION share/tuxrtd/systemd)
endif()

# --- Empaquetado (CPack) ----------------------------------------------------
set(CPACK_PACKAGE_NAME "tuxrtd")
set(CPACK_PACKAGE_VENDOR "TuxedoRT")
set(CPACK_PACKAGE_CONTACT "TuxedoRT <dev@tuxedort.local>")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "Daemon de configuración dinámica de máximo rendimiento del ecosistema TuxedoRT")
set(CPACK_PACKAGE_FILE_NAME "tuxrtd-${PROJECT_VERSION}-${TUXRTD_PKG_ARCH}")
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libc6")
set(CPACK_GENERATOR "TGZ")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/packages")
include(CPack)
