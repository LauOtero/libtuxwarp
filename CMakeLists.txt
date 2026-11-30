# =============================================================================
# libtuxwarp — Biblioteca compartida C11 de red determinista (EtherCAT + EtherTux)
#
# ABI C estable: SONAME libtuxwarp.so.0, versión 0.1.0 (ABI numérico 0x000100).
# Biblioteca autocontenida: no enlaza ni depende de ninguna librería core.
#
# Sin dependencias de terceros: sólo Threads, libm y libdl.
# =============================================================================
cmake_minimum_required(VERSION 3.16)
project(libtuxwarp VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# --- Opciones ----------------------------------------------------------------
option(BUILD_TESTS     "Build test suite" ON)
option(BUILD_BENCHMARK "Build benchmark executable" ON)
option(BUILD_TOOLS     "Install helper tools" ON)
option(BUILD_PROTOCOLS "Build the network protocols (EtherCAT + EtherTux)" ON)
option(USE_SIMD        "Enable SIMD optimizations" ON)
option(USE_HUGEPAGES   "Enable hugepages support" ON)
option(ENABLE_LTO      "Enable link-time optimization (PF-6)" ON)
option(ENABLE_NATIVE   "Build with -march=native (PF-6, no portátil)" OFF)

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_definitions(DEBUG)
endif()

find_package(Threads REQUIRED)

# --- Diagnóstico estricto (regla del proyecto: -Wall -Wextra -Werror -Wpedantic)
# Se silencian dos avisos que describen andamiaje legítimo y no defectos:
#   -Wno-unused-function : helpers SIMD/ECC (Berlekamp-Massey, Chien, kernels)
#                          que no se invocan en todas las rutas de compilación.
#   -Wno-unused-parameter: firmas de callback ABI que describen una interfaz
#                          completa aunque alguna implementación no use todos
#                          sus argumentos.
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-Wall -Wextra -Wpedantic -Werror
                        -Wno-unused-function -Wno-unused-parameter)
endif()

# --- Detección SIMD ----------------------------------------------------------
# IMPORTANTE: NO se derivan flags ISA del host de compilación. El binario base
# es PORTABLE (x86-64 baseline SSE2, AArch64 baseline NEON, RV64 baseline GC) y
# las rutas aceleradas se seleccionan EN TIEMPO DE EJECUCIÓN mediante dispatch
# congelado en hwaccel_init()/simd_init(), aislando cada ISA en funciones con
# __attribute__((target(...))). La MISMA .so funciona en cualquier CPU de la
# arquitectura, con o sin AVX-512/PMULL/Zbc, sin riesgo de SIGILL.
#
# Motivo del cambio: check_c_source_runs() ejecutaba binarios propios en el host
# de build y aplicaba -mavx2/-mavx512f a TODA la librería, atando el binario a
# la CPU del build y perdiendo aceleración si el host era más débil.
# Ver docs/ACELERACION_HARDWARE_HAL.md (diseño de la capa runtime-dispatched).
include(CheckCSourceCompiles)

# NEON es obligatorio en AArch64 (baseline); la comprobación es informativa y
# segura en cross-compilación (sólo compila, no ejecuta).
check_c_source_compiles("
    #if defined(__aarch64__)
    #include <arm_neon.h>
    int main(void) { uint64x2_t x = vdupq_n_u64(0); (void)x; return 0; }
    #else
    #error not aarch64
    #endif
" HAVE_NEON)

# SVE (PF-4): vectorización escalable en ARM64 (Jetson Orin y posteriores).
check_c_source_compiles("
    #if defined(__aarch64__) && defined(__ARM_FEATURE_SVE)
    #include <arm_sve.h>
    int main(void) { return (int)svcntb(); }
    #else
    #error no sve
    #endif
" HAVE_SVE)

# --- Cabeceras e include dirs ------------------------------------------------
# Los headers están categorizados en subcarpetas de include/. Los fuentes usan
# includes planos (p. ej. "ring.h", "libtuxwarp.h") y algunos prefijados
# ("api/abi.h", "concurrency/obs.h"), por lo que se añaden include/ y todas sus
# subcarpetas de primer nivel.
set(TUXWARP_INCLUDE_SUBDIRS api concurrency hardware libtuxwarp memory platform protocols simd)

set(TUXWARP_INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include)
foreach(_sub ${TUXWARP_INCLUDE_SUBDIRS})
    list(APPEND TUXWARP_INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include/${_sub})
endforeach()

# Cabeceras de la API pública (para instalación e IDE).
file(GLOB_RECURSE PUBLIC_HEADERS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/include/*.h)

# --- Fuentes -----------------------------------------------------------------
set(SOURCES
    # Runtime core: eventos, memoria, planificación RT, resiliencia, observabilidad
    src/core/core.c
    src/core/mem.c
    src/core/sched.c
    src/core/rt.c
    src/core/resilience.c
    src/core/obs.c
    # Plataforma: abstracción de SO + detección y validación del kernel + sondeo de red
    src/platform/tux_platform.c
    src/platform/kernel.c
    src/platform/net_probe.c
    # Capa unificada de acceso al kernel (DPDK/UIO -> AF_XDP -> AF_PACKET | BPF)
    src/platform/net_backend.c
    src/platform/net_backend_dpdk.c
    src/platform/net_backend_bpf.c
    # Cliente del daemon tuxrtd (configuración dinámica de máximo rendimiento)
    src/platform/tuxrtd_client.c
    # HAL de hardware específico: afinidad de IRQ/SMI, seguridad RT y reloj rápido
    src/hardware/irq.c
    src/hardware/power.c
    src/hardware/fastclock.c
    # HAL de aceleración por hardware (CRC-32C, GF(2^8), Reed-Solomon)
    src/hwaccel/hwaccel.c
    # Adaptador de transporte (USB, UART, CAN, Ethernet, SPI, I2C, EtherCAT, EtherTux)
    src/transport/transport.c
    src/transport/transport_ethercat.c
    src/transport/transport_ethertux.c
    # Selección de protocolo de red (EtherCAT / EtherTux)
    src/protocols/protocol.c
    # SIMD genérico, puente de eventos y benchmark
    src/simd/simd.c
    src/integration/bridge.c
    src/benchmark/benchmark.c
)

if(BUILD_PROTOCOLS)
    list(APPEND SOURCES
        # Maestro EtherCAT (hardware dedicado)
        src/protocols/ethercat/ec_frame.c
        src/protocols/ethercat/ec_socket.c
        src/protocols/ethercat/ec_master.c
        src/protocols/ethercat/ec_slave.c
        src/protocols/ethercat/ec_dc.c
        src/protocols/ethercat/ec_mailbox.c
        # EtherTux (Ethernet comercial determinista)
        src/protocols/ethertux/et_frame.c
        src/protocols/ethertux/et_fec.c
        src/protocols/ethertux/et_qos.c
        src/protocols/ethertux/et_sched.c
        src/protocols/ethertux/et_esm.c
        src/protocols/ethertux/et_sync.c
        src/protocols/ethertux/et_topology.c
        src/protocols/ethertux/et_mbx.c
        src/protocols/ethertux/et_flowagg.c
        src/protocols/ethertux/et_frm.c
        src/protocols/ethertux/et_aalid.c
        src/protocols/ethertux/et_socket.c
        src/protocols/ethertux/et_master.c
        # Modo esclave EtherTux
        src/protocols/ethertux/et_slave.c
    )
endif()

# --- Biblioteca compartida (ABI C estable y autocontenida) ---
add_library(libtuxwarp SHARED ${SOURCES})

set_target_properties(libtuxwarp PROPERTIES
    VERSION   ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    PREFIX    ""
    C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

target_compile_definitions(libtuxwarp PRIVATE BUILDING _GNU_SOURCE)

foreach(_dir ${TUXWARP_INCLUDE_DIRS})
    target_include_directories(libtuxwarp PUBLIC $<BUILD_INTERFACE:${_dir}>)
endforeach()
target_include_directories(libtuxwarp PUBLIC $<INSTALL_INTERFACE:include>)

# --- SIMD / hugepages / NATIVE / LTO ----------------------------------------
# Dispatch en tiempo de ejecución: el binario se compila con la ISA BASE de la
# arquitectura y cada ruta acelerada se aísla en funciones con target attribute
# (ver src/hwaccel/hwaccel.c y src/simd/simd.c). Por eso NO se aplican aquí
# -mavx2/-mavx512f ni defines de ISA específicos del host: eso ataría la .so a
# la CPU del build. SIMD_ENABLED sólo habilita la capa de dispatch runtime.
if(USE_SIMD)
    target_compile_definitions(libtuxwarp PRIVATE SIMD_ENABLED)
endif()

if(USE_HUGEPAGES)
    target_compile_definitions(libtuxwarp PRIVATE HUGEPAGES_ENABLED)
endif()

if(ENABLE_NATIVE)
    include(CheckCCompilerFlag)
    check_c_compiler_flag("-march=native" HAVE_MARCH_NATIVE)
    if(HAVE_MARCH_NATIVE)
        target_compile_options(libtuxwarp PRIVATE -march=native)
    endif()
endif()

set(TUXWARP_LTO_OK FALSE)
if(ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT TUXWARP_IPO_RESULT OUTPUT TUXWARP_IPO_MSG)
    if(TUXWARP_IPO_RESULT)
        set(TUXWARP_LTO_OK TRUE)
        set_property(TARGET libtuxwarp PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    else()
        message(STATUS "libtuxwarp: LTO no disponible (${TUXWARP_IPO_MSG})")
    endif()
endif()

target_link_libraries(libtuxwarp PUBLIC Threads::Threads m ${CMAKE_DL_LIBS})

# --- Enlace: eliminar la frontera PLT INTRA-biblioteca -----------------------
# Las rutas de datapath (EtherCAT/EtherTux) invocan simd_memcpy/simd_batch_zero,
# crc32_raw, ... definidas en la MISMA .so. Al tener visibilidad "default" (son
# API pública), el enlace por defecto las resuelve vía PLT —un salto extra por
# llamada para permitir interposición—, lo que domina el coste en copias
# pequeñas. -fno-semantic-interposition (compilación) + -Bsymbolic-functions
# (enlace) atan esas referencias a la definición LOCAL: la frontera PLT
# desaparece de las rutas calientes y el compilador puede incluso alinearlas
# (LTO). La ABI y la API exportada NO cambian: los consumidores externos siguen
# resolviendo los símbolos por PLT con normalidad.
# En Mach-O (Apple) el namespace de dos niveles ya impide la interposición y
# clang no acepta -fno-semantic-interposition, por lo que se omite en APPLE.
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU" AND NOT APPLE)
    target_compile_options(libtuxwarp PRIVATE -fno-semantic-interposition)
endif()
if(UNIX AND NOT APPLE)
    target_link_options(libtuxwarp PRIVATE -Wl,-Bsymbolic-functions)
endif()

# --- Ejecutable de benchmark -------------------------------------------------
if(BUILD_BENCHMARK)
    add_executable(bench tools/benchmark.c)
    target_link_libraries(bench PRIVATE libtuxwarp)
    set_target_properties(bench PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bench)
    if(TUXWARP_LTO_OK)
        set_property(TARGET bench PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif()
endif()

# --- Suites de test ----------------------------------------------------------
if(BUILD_TESTS)
    enable_testing()

    set(TEST_NAMES
        test_core test_lockfree test_rt test_resilience test_integration
        test_network test_hwaccel test_ethertux test_ethertux_v010
        test_aalid test_multi_nic test_tuxrtd
    )

    foreach(_tname ${TEST_NAMES})
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/${_tname}.c")
            add_executable(${_tname} tests/${_tname}.c)
            target_link_libraries(${_tname} PRIVATE libtuxwarp)
            set_target_properties(${_tname} PROPERTIES
                RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
            add_test(NAME ${_tname} COMMAND ${_tname})
        endif()
    endforeach()
endif()

# --- Arquitectura de empaquetado --------------------------------------------
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
    set(TUXWARP_PKG_ARCH   "aarch64")
    set(TUXWARP_DEB_ARCH   "arm64")
    set(TUXWARP_RPM_ARCH   "aarch64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "riscv64|RISCV64")
    set(TUXWARP_PKG_ARCH   "riscv64")
    set(TUXWARP_DEB_ARCH   "riscv64")
    set(TUXWARP_RPM_ARCH   "riscv64")
else()
    set(TUXWARP_PKG_ARCH   "x86_64")
    set(TUXWARP_DEB_ARCH   "amd64")
    set(TUXWARP_RPM_ARCH   "x86_64")
endif()

# --- Instalación -------------------------------------------------------------
install(TARGETS libtuxwarp
    EXPORT TuxWarpTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
    INCLUDES DESTINATION include
)

# Cabeceras públicas: se preserva la estructura de subcarpetas de include/.
install(DIRECTORY include/ DESTINATION include)

# Exportación de targets + paquete CMake para consumidores: find_package(TuxWarp).
install(EXPORT TuxWarpTargets
    FILE TuxWarpTargets.cmake
    NAMESPACE TuxWarp::
    DESTINATION lib/cmake/TuxWarp)

include(CMakePackageConfigHelpers)
configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/TuxWarpConfig.cmake.in
    ${CMAKE_BINARY_DIR}/generated/TuxWarpConfig.cmake
    INSTALL_DESTINATION lib/cmake/TuxWarp)
write_basic_package_version_file(
    ${CMAKE_BINARY_DIR}/generated/TuxWarpConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    ${CMAKE_BINARY_DIR}/generated/TuxWarpConfig.cmake
    ${CMAKE_BINARY_DIR}/generated/TuxWarpConfigVersion.cmake
    DESTINATION lib/cmake/TuxWarp)

# pkg-config: permite `pkg-config --cflags --libs libtuxwarp`.
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/libtuxwarp.pc.in
    ${CMAKE_BINARY_DIR}/generated/libtuxwarp.pc
    @ONLY)
install(FILES ${CMAKE_BINARY_DIR}/generated/libtuxwarp.pc
    DESTINATION lib/pkgconfig)

# Módulos CMake (toolchains, plantillas de empaquetado).
install(DIRECTORY cmake/ DESTINATION share/libtuxwarp/cmake)

# Scripts de build/test y ejemplos de integración (Mojo).
if(BUILD_TOOLS)
    install(DIRECTORY scripts/
        DESTINATION share/libtuxwarp/scripts
        USE_SOURCE_PERMISSIONS)
endif()
install(DIRECTORY examples/mojo/
    DESTINATION share/libtuxwarp/examples/mojo)

# --- Empaquetado (CPack) -----------------------------------------------------
set(CPACK_PACKAGE_NAME "libtuxwarp")
set(CPACK_PACKAGE_VENDOR "TuxedoRT")
set(CPACK_PACKAGE_CONTACT "TuxedoRT <dev@tuxedort.local>")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "Proveedor de red determinista (EtherCAT + EtherTux) del ecosistema TuxedoRT")
set(CPACK_PACKAGE_FILE_NAME
    "libtuxwarp-${PROJECT_VERSION}-${TUXWARP_PKG_ARCH}")
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libc6")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS OFF)
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "${TUXWARP_DEB_ARCH}")
set(CPACK_RPM_PACKAGE_REQUIRES "glibc")
set(CPACK_RPM_PACKAGE_ARCHITECTURE "${TUXWARP_RPM_ARCH}")
set(CPACK_RPM_PACKAGE_LICENSE "MIT")
set(CPACK_GENERATOR "TGZ")
find_program(TUXWARP_DPKG_DEB dpkg-deb)
if(TUXWARP_DPKG_DEB)
    list(APPEND CPACK_GENERATOR DEB)
endif()
find_program(TUXWARP_RPMBUILD rpmbuild)
if(TUXWARP_RPMBUILD)
    list(APPEND CPACK_GENERATOR RPM)
endif()
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/packages")
include(CPack)

# PKGBUILD para Arch Linux / CachyOS / Manjaro / EndeavourOS.
set(TUXWARP_ARCH_BUILD_DIR "${CMAKE_BINARY_DIR}")
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/package/PKGBUILD.in
    ${CMAKE_BINARY_DIR}/PKGBUILD
    @ONLY)

# --- Targets auxiliares ------------------------------------------------------
add_custom_target(format_warp
    COMMAND clang-format -i ${SOURCES}
    COMMENT "Formateando fuentes de libtuxwarp"
    VERBATIM)

find_program(CLANG_TIDY clang-tidy)
if(CLANG_TIDY)
    add_custom_target(tidy_warp
        COMMAND ${CLANG_TIDY} -p ${CMAKE_BINARY_DIR} ${SOURCES}
        COMMENT "Ejecutando clang-tidy sobre libtuxwarp"
        VERBATIM)
endif()
