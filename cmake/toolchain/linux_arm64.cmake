# ============================================================================
# Toolchain de compilación cruzada — Linux ARM64 (aarch64)
# ============================================================================
# Uso:
#   cmake -S . -B build/linux_arm64 \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain/linux_arm64.cmake \
#         -DCMAKE_BUILD_TYPE=RELEASE
#
# Requiere una toolchain aarch64 (p. ej. `gcc-aarch64-linux-gnu` en Debian/Ubuntu
# o `aarch64-linux-gnu-gcc` en Arch/CachyOS).
# ============================================================================

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(TUXWARP_CROSS_PREFIX "aarch64-linux-gnu" CACHE STRING "Prefijo de la toolchain cruzada")
set(CMAKE_C_COMPILER "${TUXWARP_CROSS_PREFIX}-gcc")

# Sysroot multiarch (Debian/Ubuntu). Si existe, restringe la búsqueda de
# librerías y cabeceras al árbol de la arquitectura destino.
if(EXISTS "/usr/${TUXWARP_CROSS_PREFIX}")
    set(CMAKE_FIND_ROOT_PATH "/usr/${TUXWARP_CROSS_PREFIX}")
endif()
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(TUXWARP_TARGET_ARCH "linux_arm64" CACHE STRING "Arquitectura objetivo" FORCE)
