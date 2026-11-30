# Informe de refactorización del build multi-arquitectura

## 1. Diagnóstico del problema original

El `CMakeLists.txt` original tiene un defecto estructural que **impide** el flujo multi-arquitectura que solicita. El bloque `if(BUILD_SDK)` intenta cross-compilar **cuatro arquitecturas dentro de la misma configuración de CMake**, reasignando `CMAKE_SYSTEM_NAME`, `CMAKE_SYSTEM_PROCESSOR` y `CMAKE_CROSSCOMPILING` *después* de que CMake ya ha configurado el proyecto. En CMake, esas variables **solo** pueden establecerse al inicio de la configuración (vía toolchain file); cambiarlas selectivamente no funciona. Además:

- `check_c_source_runs` (detección AVX-512/AVX2) intenta **ejecutar** binarios del host; si se fuerza `CMAKE_CROSSCOMPILING=ON`, CMake intentará ejecutar código de otra arquitectura y fallará o producirá `SIGILL`.
- `install(FILES ${PUBLIC_HEADERS})` aplana la estructura: `include/api/abi.h` termina en `include/libtuxwarp/abi.h`, rompiendo los `$<INSTALL_INTERFACE:include/api>` declarados.
- Los ejecutables de test quedan mezclados con los objetos intermedios en el árbol de build.
- `ENABLE_NATIVE` (`-march=native`) no está guardado contra cross-compilación.

La solución es **una configuración de CMake por arquitectura**, cada una con su toolchain file y su directorio `build/<arch>/`, más un script orquestador.

---

## 2. Archivos entregados

| Archivo | Acción |
|---|---|
| `CMakeLists.txt` | Modificado (ver §3) |
| `cmake/toolchains/linux-aarch64.cmake` | Nuevo |
| `cmake/toolchains/osxcross-common.cmake` | Nuevo |
| `cmake/toolchains/apple-arm64.cmake` | Nuevo |
| `cmake/toolchains/apple-x86_64.cmake` | Nuevo |
| `build-all.sh` | Nuevo |
| `REPORT.md` | Nuevo (este documento) |

---

## 3. `CMakeLists.txt` actualizado

```cmake
cmake_minimum_required(VERSION 3.16)
project(libtuxwarp VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(BUILD_TESTS     "Build test suite" ON)
option(BUILD_BENCHMARK "Build benchmark executable" ON)
option(BUILD_TOOLS     "Install helper tools" ON)
option(BUILD_PROTOCOLS "Build the network protocols (EtherCAT + EtherTux)" ON)
option(USE_SIMD        "Enable SIMD optimizations" ON)
option(USE_HUGEPAGES   "Enable hugepages support" ON)
option(ENABLE_LTO      "Enable link-time optimization (PF-6)" ON)
option(ENABLE_NATIVE   "Build with -march=native (PF-6, no portátil)" OFF)

# Forzar SIMD en cross-compilación: la detección por ejecución no es posible.
option(SIMD_FORCE_AVX512 "Force AVX-512 flags (cross-compile only)" OFF)
option(SIMD_FORCE_AVX2   "Force AVX2 flags (cross-compile only)"   OFF)

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_definitions(DEBUG)
endif()

find_package(Threads REQUIRED)

# --- SIMD detection ---------------------------------------------------------
include(CheckCSourceCompiles)
include(CheckCSourceRuns)

if(NOT CMAKE_CROSSCOMPILING)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
        set(CMAKE_REQUIRED_FLAGS "-mavx512f")
        check_c_source_runs("
            #include <immintrin.h>
            int main(void) {
                __m512i a = _mm512_set1_epi32(7);
                __m512i b = _mm512_add_epi32(a, a);
                int buf[16];
                _mm512_storeu_si512((void*)buf, b);
                return buf[0] == 14 ? 0 : 1;
            }
        " HAVE_AVX512)
        set(CMAKE_REQUIRED_FLAGS)

        set(CMAKE_REQUIRED_FLAGS "-mavx2")
        check_c_source_runs("
            #include <immintrin.h>
            int main(void) {
                __m256i a = _mm256_set1_epi32(7);
                __m256i b = _mm256_add_epi32(a, a);
                int buf[8];
                _mm256_storeu_si256((__m256i*)buf, b);
                return buf[0] == 14 ? 0 : 1;
            }
        " HAVE_AVX2)
        set(CMAKE_REQUIRED_FLAGS)
    endif()
endif()

check_c_source_compiles("
    #if defined(__aarch64__)
    #include <arm_neon.h>
    int main(void) { uint64x2_t x = vdupq_n_u64(0); (void)x; return 0; }
    #else
    #error not aarch64
    #endif
" HAVE_NEON)

# SVE (PF-4). Requiere -march=armv8-a+sve (o superior) en CFLAGS para detectar.
check_c_source_compiles("
    #if defined(__aarch64__) && defined(__ARM_FEATURE_SVE)
    #include <arm_sve.h>
    int main(void) { return (int)svcntb(); }
    #else
    #error no sve
    #endif
" HAVE_SVE)

# --- Fuentes y cabeceras ----------------------------------------------------
set(PUBLIC_HEADERS
    include/api/abi.h
    include/api/bounded.h
    include/api/resilience.h
    include/api/rt.h
    include/api/transport.h
    include/api/tuxrt.h
    include/concurrency/mpmc.h
    include/concurrency/ring.h
    include/concurrency/obs.h
    include/concurrency/tuxwarp_sched.h
    include/simd/simd.h
    include/memory/mem.h
    include/hardware/hwaccel.h
    include/hardware/kernel.h
    include/protocols/ethercat.h
    include/protocols/ethertux.h
    include/protocols/protocol.h
    include/libtuxwarp/libtuxwarp.h
)

set(SOURCES
    src/core/core.c
    src/core/mem.c
    src/core/sched.c
    src/core/rt.c
    src/core/resilience.c
    src/core/obs.c
    src/platform/kernel.c
    src/platform/net_probe.c
    src/hwaccel/hwaccel.c
    src/transport/transport.c
    src/transport/transport_ethercat.c
    src/transport/transport_ethertux.c
    src/protocols/protocol.c
    src/simd/simd.c
    src/integration/bridge.c
    src/benchmark/benchmark.c
)

if(BUILD_PROTOCOLS)
    list(APPEND SOURCES
        src/protocols/ethercat/ec_frame.c
        src/protocols/ethercat/ec_socket.c
        src/protocols/ethercat/ec_master.c
        src/protocols/ethercat/ec_slave.c
        src/protocols/ethercat/ec_dc.c
        src/protocols/ethercat/ec_mailbox.c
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
        src/protocols/ethertux/et_slave.c
    )
endif()

# --- Biblioteca compartida --------------------------------------------------
add_library(libtuxwarp SHARED ${SOURCES} ${PUBLIC_HEADERS})

set_target_properties(libtuxwarp PROPERTIES
    VERSION   ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    PREFIX    ""
    C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

target_compile_definitions(libtuxwarp PRIVATE BUILDING _GNU_SOURCE)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    target_compile_definitions(libtuxwarp PRIVATE ARCH_X86_64)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    target_compile_definitions(libtuxwarp PRIVATE ARCH_ARM64)
endif()

target_include_directories(libtuxwarp PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/libtuxwarp>
    $<INSTALL_INTERFACE:include/libtuxwarp>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/api>
    $<INSTALL_INTERFACE:include/api>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/concurrency>
    $<INSTALL_INTERFACE:include/concurrency>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/hardware>
    $<INSTALL_INTERFACE:include/hardware>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/protocols>
    $<INSTALL_INTERFACE:include/protocols>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/simd>
    $<INSTALL_INTERFACE:include/simd>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/memory>
    $<INSTALL_INTERFACE:include/memory>
)

# --- SIMD flags -------------------------------------------------------------
if(USE_SIMD)
    target_compile_definitions(libtuxwarp PRIVATE SIMD_ENABLED)

    if(HAVE_AVX512 OR SIMD_FORCE_AVX512)
        target_compile_options(libtuxwarp PRIVATE -mavx512f -mavx512dq -mavx512bw)
        target_compile_definitions(libtuxwarp PRIVATE SIMD_AVX512)
    elseif(HAVE_AVX2 OR SIMD_FORCE_AVX2)
        target_compile_options(libtuxwarp PRIVATE -mavx2)
        target_compile_definitions(libtuxwarp PRIVATE SIMD_AVX2)
    elseif(HAVE_NEON)
        target_compile_definitions(libtuxwarp PRIVATE SIMD_NEON)
    endif()
endif()

if(HAVE_SVE)
    target_compile_definitions(libtuxwarp PRIVATE SIMD_SVE)
endif()

if(USE_HUGEPAGES)
    target_compile_definitions(libtuxwarp PRIVATE HUGEPAGES_ENABLED)
endif()

# --- -march=native (solo nativo) -------------------------------------------
if(ENABLE_NATIVE AND NOT CMAKE_CROSSCOMPILING)
    include(CheckCCompilerFlag)
    check_c_compiler_flag("-march=native" HAVE_MARCH_NATIVE)
    if(HAVE_MARCH_NATIVE)
        target_compile_options(libtuxwarp PRIVATE -march=native)
    endif()
endif()

# --- LTO --------------------------------------------------------------------
if(ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT IPO_OK OUTPUT IPO_MSG)
    if(IPO_OK)
        set_property(TARGET libtuxwarp PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    else()
        message(STATUS "libtuxwarp: LTO no disponible (${IPO_MSG})")
    endif()
endif()

target_link_libraries(libtuxwarp PUBLIC Threads::Threads m ${CMAKE_DL_LIBS})

# --- Benchmark --------------------------------------------------------------
if(BUILD_BENCHMARK)
    add_executable(bench tools/benchmark.c)
    target_link_libraries(bench PRIVATE libtuxwarp)
    set_target_properties(bench PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bench"
    )
    if(ENABLE_LTO AND IPO_OK)
        set_property(TARGET bench PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif()
endif()

# --- Test suite -------------------------------------------------------------
if(BUILD_TESTS)
    enable_testing()

    set(TEST_SOURCES
        tests/test_core.c
        tests/test_lockfree.c
        tests/test_rt.c
        tests/test_resilience.c
        tests/test_integration.c
        tests/test_network.c
        tests/test_hwaccel.c
        tests/test_ethertux.c
        tests/test_ethertux_v010.c
        tests/test_aalid.c
        tests/test_multi_nic.c
    )

    set(TEST_NAMES
        test_core test_lockfree test_rt test_resilience test_integration
        test_network test_hwaccel test_ethertux test_ethertux_v010
        test_aalid test_multi_nic
    )

    list(LENGTH TEST_SOURCES _n)
    set(_i 0)
    foreach(_src ${TEST_SOURCES})
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_src}")
            list(GET TEST_NAMES ${_i} _tname)
            add_executable(${_tname} ${_src})
            target_link_libraries(${_tname} PRIVATE libtuxwarp)
            set_target_properties(${_tname} PROPERTIES
                RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
            )
            add_test(NAME ${_tname} COMMAND ${_tname})
        endif()
        math(EXPR _i "${_i} + 1")
    endforeach()
endif()

# --- Instalación ------------------------------------------------------------
install(TARGETS libtuxwarp
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)

# Preserva la estructura include/api/, include/concurrency/, etc.
install(DIRECTORY include/
    DESTINATION include
    FILES_MATCHING PATTERN "*.h"
)

install(DIRECTORY cmake/
    DESTINATION share/libtuxwarp/cmake
)

if(BUILD_TOOLS)
    install(DIRECTORY scripts/
        DESTINATION share/libtuxwarp/scripts
        USE_SOURCE_PERMISSIONS
    )
endif()
```

**Cambios funcionales clave:**
- **Eliminado** el bloque `if(BUILD_SDK)` completo (roto por diseño).
- **Eliminado** `if(NOT BUILD_SDK)` vacío.
- Añadido `RUNTIME_OUTPUT_DIRECTORY` → tests en `${CMAKE_BINARY_DIR}/tests/`, bench en `${CMAKE_BINARY_DIR}/bench/`.
- `install(DIRECTORY include/ …)` sustituye al `install(FILES ${PUBLIC_HEADERS})` que aplanaba la estructura.
- `ENABLE_NATIVE` ahora exige `NOT CMAKE_CROSSCOMPILING`.
- Nuevas opciones `SIMD_FORCE_AVX512` / `SIMD_FORCE_AVX2` para cross-compilar con SIMD conocido.

---

## 4. `cmake/toolchains/linux-aarch64.cmake`

```cmake
# Cross-compilación x86_64 -> aarch64 Linux.
# Requiere: gcc-aarch64-linux-gnu (Debian/Ubuntu: apt install gcc-aarch64-linux-gnu)
#
# Uso:
#   cmake -B build/linux-arm64 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/linux-aarch64.cmake

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)

set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Sin -march=native: el host no es el target.
set(ENABLE_NATIVE OFF CACHE BOOL "" FORCE)
```

---

## 5. `cmake/toolchains/osxcross-common.cmake`

```cmake
# Configuración compartida de OSXCross para los toolchains Apple.
# Requiere la variable OSXCROSS_ROOT (env o -DOSXCROSS_ROOT=...)
#
# Layout esperado de OSXCross:
#   $OSXCROSS_ROOT/target/bin/{o64-clang,oa64-clang,x86_64-apple-darwin*-clang,...}
#   $OSXCROSS_ROOT/target/SDK/MacOSX*.sdk

if(NOT DEFINED OSXCROSS_ROOT)
    if(DEFINED ENV{OSXCROSS_ROOT})
        set(OSXCROSS_ROOT "$ENV{OSXCROSS_ROOT}")
    else()
        message(FATAL_ERROR
            "OSXCROSS_ROOT no definido. Exporta OSXCROSS_ROOT o pasa -DOSXCROSS_ROOT=...")
    endif()
endif()

if(NOT EXISTS "${OSXCROSS_ROOT}/target/bin")
    message(FATAL_ERROR "OSXCROSS_ROOT inválido: ${OSXCROSS_ROOT}/target/bin no existe")
endif()

set(OSXCROSS_BIN "${OSXCROSS_ROOT}/target/bin")

file(GLOB _osxcross_sdk_dirs "${OSXCROSS_ROOT}/target/SDK/MacOSX*.sdk")
if(NOT _osxcross_sdk_dirs)
    message(FATAL_ERROR "No hay MacOSX*.sdk en ${OSXCROSS_ROOT}/target/SDK")
endif()
list(GET _osxcross_sdk_dirs 0 OSXCROSS_SDK)

message(STATUS "osxcross: bin=${OSXCROSS_BIN}")
message(STATUS "osxcross: sdk=${OSXCROSS_SDK}")

set(CMAKE_SYSTEM_NAME Darwin)
set(CMAKE_FIND_ROOT_PATH "${OSXCROSS_SDK}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(ENABLE_NATIVE OFF CACHE BOOL "" FORCE)
```

---

## 6. `cmake/toolchains/apple-arm64.cmake`

```cmake
# Cross-compilación a macOS arm64 vía OSXCross.
# Uso:
#   cmake -B build/apple-arm64 \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/apple-arm64.cmake \
#         -DOSXCROSS_ROOT=/ruta/a/osxcross

include("${CMAKE_CURRENT_LIST_DIR}/osxcross-common.cmake")

set(CMAKE_SYSTEM_PROCESSOR arm64)
set(CMAKE_OSX_ARCHITECTURES arm64)

# Preferir el wrapper versionado (tiene el SDK embebido) y caer a oa64-clang.
file(GLOB _cc "${OSXCROSS_BIN}/arm64-apple-darwin*-clang")
if(_cc)
    list(GET _cc 0 CMAKE_C_COMPILER)
elseif(EXISTS "${OSXCROSS_BIN}/oa64-clang")
    set(CMAKE_C_COMPILER "${OSXCROSS_BIN}/oa64-clang")
else()
    message(FATAL_ERROR "No hay clang arm64 de OSXCross en ${OSXCROSS_BIN}")
endif()

set(CMAKE_C_FLAGS_INIT "-isysroot ${OSXCROSS_SDK}")
```

---

## 7. `cmake/toolchains/apple-x86_64.cmake`

```cmake
# Cross-compilación a macOS x86_64 vía OSXCross.
# Uso:
#   cmake -B build/apple-x86_64 \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/apple-x86_64.cmake \
#         -DOSXCROSS_ROOT=/ruta/a/osxcross

include("${CMAKE_CURRENT_LIST_DIR}/osxcross-common.cmake")

set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_OSX_ARCHITECTURES x86_64)

file(GLOB _cc "${OSXCROSS_BIN}/x86_64-apple-darwin*-clang")
if(_cc)
    list(GET _cc 0 CMAKE_C_COMPILER)
elseif(EXISTS "${OSXCROSS_BIN}/o64-clang")
    set(CMAKE_C_COMPILER "${OSXCROSS_BIN}/o64-clang")
else()
    message(FATAL_ERROR "No hay clang x86_64 de OSXCross en ${OSXCROSS_BIN}")
endif()

set(CMAKE_C_FLAGS_INIT "-isysroot ${OSXCROSS_SDK}")

# Todos los Macs Intel desde 2013 soportan AVX2. Seguro habilitarlo.
set(SIMD_FORCE_AVX2 ON CACHE BOOL "" FORCE)
```

---

## 8. `build-all.sh`

```bash
#!/usr/bin/env bash
# Construye libtuxwarp para linux-x86_64, linux-arm64, apple-x86_64, apple-arm64.
# Ejecuta la suite de tests solo en la build nativa (los binarios cross no son ejecutables).
# Ensambla el SDK en sdk/lib/<arch>/ y sdk/include/.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${SCRIPT_DIR}"

BUILD_DIR="${SCRIPT_DIR}/build"
SDK_DIR="${SCRIPT_DIR}/sdk"
TOOLCHAINS="${SCRIPT_DIR}/cmake/toolchains"
JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"

# --- Helpers ---------------------------------------------------------------
log()   { printf '\033[1;34m==>\033[0m %s\n' "$*"; }
ok()    { printf '\033[1;32m  ✓\033[0m %s\n' "$*"; }
warn()  { printf '\033[1;33m  !\033[0m %s\n' "$*"; }
fail()  { printf '\033[1;31m  ✗\033[0m %s\n' "$*" >&2; }

have_cmd() { command -v "$1" >/dev/null 2>&1; }

osxcross_available() {
    local root="${OSXCROSS_ROOT:-}"
    [[ -n "${root}" && -d "${root}/target/bin" ]] || return 1
    compgen -G "${root}/target/bin/arm64-apple-darwin*-clang" >/dev/null 2>&1 \
        || compgen -G "${root}/target/bin/oa64-clang" >/dev/null 2>&1
}

# Copia cabeceras preservando la estructura include/.
install_sdk_headers() {
    local dest="$1"
    mkdir -p "${dest}"
    ( cd "${SCRIPT_DIR}/include" && \
      find . -name '*.h' -print0 | while IFS= read -r -d '' h; do
          mkdir -p "${dest}/$(dirname "${h}")"
          cp "${h}" "${dest}/${h}"
      done )
}

install_sdk_libs() {
    local arch="$1"; shift
    local src="$1"
    local dest="${SDK_DIR}/lib/${arch}"
    mkdir -p "${dest}"

    # Linux: .so*  |  macOS: *.dylib
    shopt -s nullglob
    local copied=0
    for f in "${src}"/libtuxwarp.so* "${src}"/libtuxwarp*.dylib; do
        cp -P "${f}" "${dest}/" && copied=1
    done
    shopt -u nullglob

    if [[ "${copied}" -eq 0 ]]; then
        fail "No se encontraron librerías en ${src}"
        return 1
    fi
    ok "librerías → ${dest}"
    install_sdk_headers "${dest}/include"
}

# --- Preparación -----------------------------------------------------------
log "libtuxwarp build-all"
echo "  BUILD_DIR      = ${BUILD_DIR}"
echo "  SDK_DIR        = ${SDK_DIR}"
echo "  JOBS           = ${JOBS}"
echo "  OSXCROSS_ROOT  = ${OSXCROSS_ROOT:-<no definido>}"
echo

mkdir -p "${BUILD_DIR}" "${SDK_DIR}/lib" "${SDK_DIR}/include"

# Cabeceras compartidas (idénticas para todas las arquitecturas).
log "Cabeceras compartidas → ${SDK_DIR}/include"
install_sdk_headers "${SDK_DIR}/include"
ok "sdk/include poblado"

# ============================================================================
# 1) Linux x86_64 (nativo) — con tests y benchmark
# ============================================================================
log "[1/4] Linux x86_64 (nativo, tests ON)"
cmake -S . -B "${BUILD_DIR}/linux-x86_64" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DBUILD_TESTS=ON \
    -DBUILD_BENCHMARK=ON \
    -DBUILD_TOOLS=ON

cmake --build "${BUILD_DIR}/linux-x86_64" --parallel "${JOBS}"

log "Ejecutando tests (ctest)"
ctest --test-dir "${BUILD_DIR}/linux-x86_64" --output-on-failure

install_sdk_libs "linux-x86_64" "${BUILD_DIR}/linux-x86_64"

# ============================================================================
# 2) Linux arm64 (cross)
# ============================================================================
log "[2/4] Linux arm64 (cross)"
if have_cmd aarch64-linux-gnu-gcc; then
    cmake -S . -B "${BUILD_DIR}/linux-arm64" \
        -DCMAKE_TOOLCHAIN_FILE="${TOOLCHAINS}/linux-aarch64.cmake" \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTS=OFF \
        -DBUILD_BENCHMARK=OFF \
        -DBUILD_TOOLS=OFF

    cmake --build "${BUILD_DIR}/linux-arm64" --parallel "${JOBS}"
    install_sdk_libs "linux-arm64" "${BUILD_DIR}/linux-arm64"
else
    warn "aarch64-linux-gnu-gcc no encontrado → se omite linux-arm64"
    warn "  Debian/Ubuntu: sudo apt install gcc-aarch64-linux-gnu"
fi

# ============================================================================
# 3) Apple arm64 (OSXCross)
# 4) Apple x86_64 (OSXCross)
# ============================================================================
if osxcross_available; then
    log "[3/4] Apple arm64 (OSXCross)"
    cmake -S . -B "${BUILD_DIR}/apple-arm64" \
        -DCMAKE_TOOLCHAIN_FILE="${TOOLCHAINS}/apple-arm64.cmake" \
        -DOSXCROSS_ROOT="${OSXCROSS_ROOT}" \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTS=OFF \
        -DBUILD_BENCHMARK=OFF \
        -DBUILD_TOOLS=OFF

    cmake --build "${BUILD_DIR}/apple-arm64" --parallel "${JOBS}"
    install_sdk_libs "apple-arm64" "${BUILD_DIR}/apple-arm64"

    log "[4/4] Apple x86_64 (OSXCross)"
    cmake -S . -B "${BUILD_DIR}/apple-x86_64" \
        -DCMAKE_TOOLCHAIN_FILE="${TOOLCHAINS}/apple-x86_64.cmake" \
        -DOSXCROSS_ROOT="${OSXCROSS_ROOT}" \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTS=OFF \
        -DBUILD_BENCHMARK=OFF \
        -DBUILD_TOOLS=OFF

    cmake --build "${BUILD_DIR}/apple-x86_64" --parallel "${JOBS}"
    install_sdk_libs "apple-x86_64" "${BUILD_DIR}/apple-x86_64"
else
    warn "OSXCross no disponible → se omiten apple-arm64 y apple-x86_64"
    warn "  Exporta OSXCROSS_ROOT=/ruta/a/osxcross para habilitarlos."
fi

# ============================================================================
# Verificación final
# ============================================================================
log "Verificando arquitecturas del SDK"
for lib in "${SDK_DIR}"/lib/*/libtuxwarp*; do
    [[ -f "${lib}" ]] || continue
    printf '  %-50s ' "${lib#${SDK_DIR}/}"
    if have_cmd file; then
        file -b "${lib}" | sed 's/,.*//'
    else
        echo "(file no disponible)"
    fi
done

echo
log "Build completado"
echo
echo "Árbol SDK:"
find "${SDK_DIR}" -maxdepth 3 -type d | sed 's|^|  |' | sort
echo
echo "Librerías:"
find "${SDK_DIR}/lib" -maxdepth 2 \( -name 'libtuxwarp*.so*' -o -name 'libtuxwarp*.dylib' \) \
     -printf '  %p\n' 2>/dev/null || \
    find "${SDK_DIR}/lib" -maxdepth 2 \( -name 'libtuxwarp*.so*' -o -name 'libtuxwarp*.dylib' \) \
         -exec echo '  {}' \;
```

---

## 9. Estructura de carpetas resultante

Tras ejecutar `./build-all.sh` (con `gcc-aarch64-linux-gnu` instalado y `OSXCROSS_ROOT` definido):

```
libtuxwarp/
├── CMakeLists.txt
├── build-all.sh
├── REPORT.md
├── cmake/
│   └── toolchains/
│       ├── linux-aarch64.cmake
│       ├── osxcross-common.cmake
│       ├── apple-arm64.cmake
│       └── apple-x86_64.cmake
│
├── build/
│   ├── linux-x86_64/                       # build nativo, con tests
│   │   ├── tests/                          # ← ejecutables de test
│   │   │   ├── test_core
│   │   │   ├── test_lockfree
│   │   │   ├── test_rt
│   │   │   ├── test_resilience
│   │   │   ├── test_integration
│   │   │   ├── test_network
│   │   │   ├── test_hwaccel
│   │   │   ├── test_ethertux
│   │   │   ├── test_ethertux_v010
│   │   │   ├── test_aalid
│   │   │   └── test_multi_nic
│   │   ├── bench/
│   │   │   └── bench
│   │   ├── CMakeCache.txt
│   │   ├── CTestTestfile.cmake
│   │   ├── libtuxwarp.so              (symlink)
│   │   ├── libtuxwarp.so.0            (symlink)
│   │   ├── libtuxwarp.so.0.1.0
│   │   ├── CMakeFiles/
│   │   └── ...
│   │
│   ├── linux-arm64/                        # cross aarch64, solo librería
│   │   ├── libtuxwarp.so
│   │   ├── libtuxwarp.so.0
│   │   ├── libtuxwarp.so.0.1.0
│   │   └── ...
│   │
│   ├── apple-arm64/                        # cross macOS arm64
│   │   ├── libtuxwarp.dylib            (symlink)
│   │   ├── libtuxwarp.0.dylib          (symlink)
│   │   ├── libtuxwarp.0.1.0.dylib
│   │   └── ...
│   │
│   └── apple-x86_64/                       # cross macOS x86_64
│       ├── libtuxwarp.dylib
│       ├── libtuxwarp.0.dylib
│       ├── libtuxwarp.0.1.0.dylib
│       └── ...
│
├── sdk/
│   ├── include/                            # cabeceras compartidas (idénticas por arch)
│   │   ├── api/
│   │   │   ├── abi.h
│   │   │   ├── bounded.h
│   │   │   ├── resilience.h
│   │   │   ├── rt.h
│   │   │   ├── transport.h
│   │   │   └── tuxrt.h
│   │   ├── concurrency/
│   │   │   ├── mpmc.h
│   │   │   ├── ring.h
│   │   │   ├── obs.h
│   │   │   └── tuxwarp_sched.h
│   │   ├── simd/simd.h
│   │   ├── memory/mem.h
│   │   ├── hardware/
│   │   │   ├── hwaccel.h
│   │   │   └── kernel.h
│   │   ├── protocols/
│   │   │   ├── ethercat.h
│   │   │   ├── ethertux.h
│   │   │   └── protocol.h
│   │   └── libtuxwarp/libtuxwarp.h
│   │
│   └── lib/
│       ├── linux-x86_64/
│       │   ├── libtuxwarp.so → libtuxwarp.so.0 → libtuxwarp.so.0.1.0
│       │   ├── libtuxwarp.so.0
│       │   ├── libtuxwarp.so.0.1.0
│       │   └── include/                    # copia per-arch (redundante, opcional)
│       │       └── … (misma estructura)
│       │
│       ├── linux-arm64/
│       │   ├── libtuxwarp.so*
│       │   └── include/
│       │
│       ├── apple-arm64/
│       │   ├── libtuxwarp.dylib*
│       │   └── include/
│       │
│       └── apple-x86_64/
│           ├── libtuxwarp.dylib*
│           └── include/
│
└── (resto del repo: include/, src/, tests/, tools/, scripts/ …)
```

**Notas sobre el layout:**
- Tests y benchmark quedan **exclusivamente** bajo `build/linux-x86_64/tests/` y `…/bench/`. Las builds cross no generan ejecutables de test (sus binarios no son ejecutables en el host).
- `sdk/lib/<arch>/` contiene la librería de esa arquitectura en la raíz (no en un subdir `lib/`), gracias a la copia explícita en `install_sdk_libs()`.
- Las cabeceras son **idénticas** para las cuatro arquitecturas porque el código usa `#if defined(ARCH_X86_64)`/`ARCH_ARM64`, macros que define el propio build. Aun así se copian también en cada `sdk/lib/<arch>/include/` para que cada carpeta de arquitectura sea autocontenida, como se solicitó.
- `sdk/include/` es la copia canónica compartida para consumidores que no quieran atarse a una arquitectura concreta.

---

## 10. Ejecución y verificación

### Requisitos previos

```bash
# Cross Linux arm64
sudo apt install gcc-aarch64-linux-gnu          # Debian/Ubuntu
# o: sudo dnf install gcc-aarch64-linux-gnu     # Fedora

# Cross macOS (opcional pero necesario para Apple)
export OSXCROSS_ROOT="$HOME/osxcross"
# osxcross debe tener al menos un MacOSX*.sdk en $OSXCROSS_ROOT/target/SDK
```

### Ejecución

```bash
chmod +x build-all.sh
./build-all.sh
```

### Verificación manual

```bash
# Tests nativos
ctest --test-dir build/linux-x86_64 --output-on-failure

# Arquitectura de cada librería del SDK
file sdk/lib/linux-x86_64/libtuxwarp.so.0.1.0
# → ELF 64-bit LSB shared object, x86-64
file sdk/lib/linux-arm64/libtuxwarp.so.0.1.0
# → ELF 64-bit LSB shared object, ARM aarch64
file sdk/lib/apple-arm64/libtuxwarp.0.1.0.dylib
# → Mach-O 64-bit dynamically linked shared library, arm64
file sdk/lib/apple-x86_64/libtuxwarp.0.1.0.dylib
# → Mach-O 64-bit dynamically linked shared library, x86_64

# Contenido del SDK
find sdk -maxdepth 3 -type d | sort
find sdk/lib -maxdepth 2 -type f -name 'libtuxwarp*' | sort
```

---

## 11. Limitaciones y notas

1. **OSXCross es imprescindible** para generar artefactos Apple desde Linux. Sin él, `build-all.sh` omite esas dos arquitecturas con un mensaje claro. Alternativa: ejecutar las builds Apple en un host macOS con Xcode (`-DCMAKE_OSX_ARCHITECTURES=arm64` y `x86_64` de forma nativa).
2. **SIMD en cross-compile:** la detección por `check_c_source_runs` no puede ejecutarse para el target. Por defecto las builds cross se compilan sin `-mavx*`; para Apple x86_64 el toolchain activa `SIMD_FORCE_AVX2=ON` (todos los Macs Intel desde 2013 lo soportan). Para forzar AVX-512 en un target concreto, pasar `-DSIMD_FORCE_AVX512=ON`.
3. **SVE (ARM64):** la detección existente requiere `-march=armv8-a+sve` en `CMAKE_C_FLAGS`; sin él, `__ARM_FEATURE_SVE` no se define y `HAVE_SVE` queda desactivado. Es un comportamiento preexistente, no introducido por esta refactorización.
4. **`BUILD_SDK` eliminado:** la opción se quitó de `CMakeLists.txt`. Pasar `-DBUILD_SDK=ON` ahora genera un aviso de variable no usada, pero no rompe la configuración. La generación del SDK se hace vía `build-all.sh`.
5. **`ENABLE_LTO` en cross-compile:** funciona si el toolchain soporta LTO (`aarch64-linux-gnu-gcc` y OSXCross-clang lo hacen en configuraciones modernas). Si `check_ipo_supported` falla, se desactiva automáticamente con un mensaje.
6. **Cabeceras per-arch duplicadas:** son idénticas por diseño. Si en el futuro alguna cabecera pública expone anchos SIMD o `sizeof` dependiente de la arquitectura, el layout `sdk/lib/<arch>/include/` ya está preparado para albergar variantes.