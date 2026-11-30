# ============================================================================
# Toolchain de compilación cruzada — Linux RISC-V 64 (rv64)
# ============================================================================
# Uso:
#   cmake -S . -B build/linux_riscv64 \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain/linux_riscv64.cmake \
#         -DCMAKE_BUILD_TYPE=RELEASE
#
# Requiere una toolchain riscv64 (p. ej. `gcc-riscv64-linux-gnu` en
# Debian/Ubuntu o `riscv64-linux-gnu-gcc` en Arch/CachyOS).
#
# ISA base RV64GC + lp64d: PORTABLE entre núcleos RISC-V. Las extensiones
# aceleradas (Zbc = clmul/clmulh) NO se habilitan aquí: la HAL las aísla y las
# selecciona en tiempo de ejecución (riscv_hwprobe). Para forzar la ruta Zbc
# añádase `-DCMAKE_C_FLAGS_INIT=-march=rv64gc_zbc` al configurar.
# ============================================================================

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR riscv64)

set(TUXWARP_CROSS_PREFIX "riscv64-linux-gnu" CACHE STRING "Prefijo de la toolchain cruzada")
set(CMAKE_C_COMPILER "${TUXWARP_CROSS_PREFIX}-gcc")

# ISA base portable (sin Zbc): el binario resultante corre en cualquier RV64GC.
set(CMAKE_C_FLAGS_INIT "-march=rv64gc -mabi=lp64d")

# Sysroot multiarch (Debian/Ubuntu). Si existe, restringe la búsqueda de
# librerías y cabeceras al árbol de la arquitectura destino.
if(EXISTS "/usr/${TUXWARP_CROSS_PREFIX}")
    set(CMAKE_FIND_ROOT_PATH "/usr/${TUXWARP_CROSS_PREFIX}")
endif()
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(TUXWARP_TARGET_ARCH "linux_riscv64" CACHE STRING "Arquitectura objetivo" FORCE)
