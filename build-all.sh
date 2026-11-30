#!/usr/bin/env bash
# Construye libtuxwarp para linux-x86_64, linux-arm64, linux-riscv64, apple-x86_64, apple-arm64.
# Ejecuta la suite de tests solo en la build nativa (los binarios cross no son ejecutables).
# Ensambla el SDK en sdk/lib/<arch>/ y sdk/include/<arch>/ (API por arquitectura).
# Uso: ./build-all.sh [--arch=linux-x86_64,linux-arm64,linux-riscv64,apple-x86_64,apple-arm64] [--all] [--list] [--help]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${SCRIPT_DIR}"

BUILD_DIR="${SCRIPT_DIR}/build"
SDK_DIR="${SCRIPT_DIR}/sdk"
TOOLCHAINS="${SCRIPT_DIR}/cmake/toolchain"
JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"

# --- Configuración de arquitecturas soportadas ---
declare -A ARCH_CONFIG=(
    ["linux-x86_64"]="native|ON|ON|ON|"  # toolchain|tests|benchmark|tools
    ["linux-arm64"]="${TOOLCHAINS}/linux_arm64.cmake|OFF|OFF|OFF"
    ["linux-riscv64"]="${TOOLCHAINS}/linux_riscv64.cmake|OFF|OFF|OFF"
    ["apple-arm64"]="${TOOLCHAINS}/apple_arm64.cmake|OFF|OFF|OFF"
    ["apple-x86_64"]="${TOOLCHAINS}/apple_x86_64.cmake|OFF|OFF|OFF"
)

# Arquitecturas por defecto (nativo + cross disponibles)
DEFAULT_ARCHS=("linux-x86_64" "linux-arm64")
# Si OSXCross disponible, añadir apple
ALL_ARCHS=("linux-x86_64" "linux-arm64" "linux-riscv64" "apple-arm64" "apple-x86_64")

SELECTED_ARCHS=()
BUILD_ALL=false
LIST_ONLY=false
HEADERS_ONLY=false

# --- Helpers ---------------------------------------------------------------
log()   { printf '\033[1;34m==>\033[0m %s\n' "$*" >&2; }
ok()    { printf '\033[1;32m  ✓\033[0m %s\n' "$*" >&2; }
warn()  { printf '\033[1;33m  !\033[0m %s\n' "$*" >&2; }
fail()  { printf '\033[1;31m  ✗\033[0m %s\n' "$*" >&2; }

have_cmd() { command -v "$1" >/dev/null 2>&1; }

# Devuelve el primer directorio del PATH que contenga un clang de OSXCross.
# Acepta tanto los nombres legacy del tarball (osxcross-conf, o64-clang) como
# los nombres versionados que produce OSXCross al compilarse desde fuente
# (p. ej. `aarch64-apple-darwin20.4-clang`, `x86_64-apple-darwin20.4-clang`).
osxcross_dir_in_path() {
    local dir
    local IFS=':'
    for dir in ${PATH}; do
        [[ -n "${dir}" ]] || continue
        if compgen -G "${dir}/osxcross-conf" >/dev/null 2>&1 \
           || compgen -G "${dir}/o64-clang" >/dev/null 2>&1 \
           || compgen -G "${dir}/*-apple-darwin*-clang" >/dev/null 2>&1; then
            printf '%s\n' "${dir}"
            return 0
        fi
    done
    return 1
}

# Solo instalar headers (sin compilar)
install_headers_only() {
    log "Instalando solo headers en SDK..."
    for arch in "${VALID_ARCHS[@]}"; do
        install_sdk_headers "${arch}"
    done
    log "Headers instalados para: ${VALID_ARCHS[*]}"
}

# Detecta OSXCross automáticamente en ubicaciones comunes (basado en x.sh)
detect_osxcross() {
    local osxcross_bin=""
    local metodo=""

    # 1. Nivel 1: Comprobar si ya está en el PATH activo.
    #    Se aceptan nombres legacy del tarball y nombres versionados
    #    (p. ej. `aarch64-apple-darwin20.4-clang`) de builds desde fuente.
    if have_cmd osxcross-conf; then
        osxcross_bin="$(dirname "$(command -v osxcross-conf)")"
        metodo="Variable PATH del sistema (osxcross-conf)"
    elif have_cmd o64-clang; then
        osxcross_bin="$(dirname "$(command -v o64-clang)")"
        metodo="Variable PATH del sistema (o64-clang)"
    elif have_cmd arm64-apple-darwin-clang; then
        osxcross_bin="$(dirname "$(command -v arm64-apple-darwin-clang)")"
        metodo="Variable PATH del sistema (arm64-apple-darwin-clang)"
    else
        local path_hit
        if path_hit="$(osxcross_dir_in_path)"; then
            osxcross_bin="${path_hit}"
            metodo="Variable PATH del sistema (*-apple-darwin*-clang)"
        fi
    fi

    # 2. Nivel 2: Variable de entorno OSXCROSS_ROOT (prioridad alta si está definida)
    if [[ -z "${osxcross_bin}" && -n "${OSXCROSS_ROOT:-}" && -d "${OSXCROSS_ROOT}/target/bin" ]]; then
        osxcross_bin="${OSXCROSS_ROOT}/target/bin"
        metodo="Variable OSXCROSS_ROOT"
    fi

    # 3. Nivel 3: Consultar gestores de paquetes.
    #    Solo se acepta el paquete si su raíz usa el layout estándar
    #    (<root>/target/bin + <root>/target/SDK) que exigen los toolchains de
    #    cmake/toolchain/. Paquetes con layout legacy (p. ej. osx-ndk-x86, que
    #    instala <root>/bin y SDK distintos) se descartan aquí para que los
    #    niveles siguientes localicen una instalación compatible.
    if [[ -z "${osxcross_bin}" ]]; then
        local pkg_file="" pkg_root=""
        # Arch Linux / CachyOS / Manjaro (pacman)
        if have_cmd pacman; then
            pkg_file=$(pacman -Qlq osxcross osxcross-git 2>/dev/null | grep -E '/bin/(osxcross-conf|o64-clang)$' | head -n 1)
            metodo="Gestor de paquetes pacman (Arch/CachyOS)"
        # Debian / Ubuntu / Mint (dpkg)
        elif have_cmd dpkg-query; then
            pkg_file=$(dpkg-query -L osxcross 2>/dev/null | grep -E '/bin/(osxcross-conf|o64-clang)$' | head -n 1)
            metodo="Gestor de paquetes dpkg (Debian/Ubuntu)"
        # Fedora / RHEL / openSUSE (rpm)
        elif have_cmd rpm; then
            pkg_file=$(rpm -ql osxcross 2>/dev/null | grep -E '/bin/(osxcross-conf|o64-clang)$' | head -n 1)
            metodo="Gestor de paquetes RPM (Fedora/RHEL/openSUSE)"
        fi
        if [[ -n "${pkg_file}" ]]; then
            pkg_root="$(dirname "$(dirname "${pkg_file}")")"
            if [[ -d "${pkg_root}/target/bin" && -d "${pkg_root}/target/SDK" ]]; then
                osxcross_bin="$(dirname "${pkg_file}")"
            else
                # Layout legacy incompatible: se descarta y se sigue buscando.
                osxcross_bin=""
                metodo=""
            fi
        fi
    fi

    # 4. Nivel 4: Buscar en rutas habituales (Homebrew, Nix, compilación manual, contenedores).
    #    Se prioriza el layout estándar de OSXCross (<root>/target/bin) sobre el
    #    legacy (<root>/bin, p. ej. osx-ndk-x86): solo el primero aporta el SDK
    #    bajo target/SDK y arm64, y es el único que entienden los toolchains de
    #    cmake/toolchain/. El nivel 5 valida además este layout.
    if [[ -z "${osxcross_bin}" ]]; then
        local standard_paths=(
            # Layout estándar OSXCross: <root>/target/bin
            "${HOME}/osxcross/target/bin"
            "/opt/osxcross/target/bin"
            "/usr/local/osxcross/target/bin"
            "/usr/lib/osxcross/target/bin"
            # Layout legacy / otros (p. ej. osx-ndk-x86): <root>/bin
            "/usr/local/osx-ndk-x86/bin"
            "/opt/osx-ndk-x86/bin"
            "/usr/osx-ndk-x86/bin"
            "/usr/local/osxcross/bin"
            "/opt/osxcross/bin"
            "/usr/lib/osxcross/bin"
            "/home/linuxbrew/.linuxbrew/bin"
            "${HOME}/.linuxbrew/bin"
            "${HOME}/.nix-profile/bin"
            "${HOME}/.local/osxcross/bin"
        )

        # Homebrew (Linux y macOS)
        if have_cmd brew; then
            local brew_prefix
            brew_prefix="$(brew --prefix 2>/dev/null)"
            if [[ -n "${brew_prefix}" ]]; then
                standard_paths+=("${brew_prefix}/bin")
                standard_paths+=("${brew_prefix}/osxcross/bin")
            fi
        fi

        for ruta in "${standard_paths[@]}"; do
            if [[ -x "${ruta}/osxcross-conf" ]] || [[ -x "${ruta}/o64-clang" ]] \
               || compgen -G "${ruta}/*-apple-darwin*-clang" >/dev/null 2>&1; then
                osxcross_bin="${ruta}"
                metodo="Búsqueda en directorios estándar"
                break
            fi
        done
    fi

    # 5. Nivel 5: Validar que la raíz hallada usa el layout estándar de OSXCross
    #    (<root>/target/bin con clangs *-apple-darwin*-* y <root>/target/SDK con
    #    MacOSX*.sdk). Es el único layout compatible con los toolchains de
    #    cmake/toolchain/. Se descarta el legacy (<root>/bin), que no aporta un
    #    SDK utilizable ni arm64.
    if [[ -n "${osxcross_bin}" ]]; then
        local osxcross_root
        if [[ "${osxcross_bin}" == */target/bin ]]; then
            osxcross_root="$(dirname "$(dirname "${osxcross_bin}")")"
        else
            osxcross_root="$(dirname "${osxcross_bin}")"
        fi

        local has_bin=false
        local has_sdk=false

        if [[ -d "${osxcross_root}/target/bin" ]] \
           && compgen -G "${osxcross_root}/target/bin/*-apple-darwin*-clang" >/dev/null 2>&1; then
            has_bin=true
        fi

        if [[ -d "${osxcross_root}/target/SDK" ]] \
           && compgen -G "${osxcross_root}/target/SDK/MacOSX*.sdk" >/dev/null 2>&1; then
            has_sdk=true
        fi

        if [[ "${has_bin}" == true && "${has_sdk}" == true ]]; then
            log "OSXCross detectado: ${metodo}"
            log "  Raíz: ${osxcross_root}"
            log "  Binarios: ${osxcross_bin}"
            echo "${osxcross_root}"
            return 0
        fi
    fi

    return 1
}

osxcross_available() {
    local root
    root="$(detect_osxcross)" || return 1
    export OSXCROSS_ROOT="${root}"
    return 0
}

usage() {
    cat <<EOF
Uso: $0 [OPCIONES]

Opciones:
  --arch=LISTA       Arquitecturas a compilar (separadas por coma)
                     Disponibles: linux-x86_64, linux-arm64, apple-x86_64, apple-arm64
                     Ejemplo: --arch=linux-x86_64,linux-arm64
  --all              Compilar todas las arquitecturas disponibles
  --list             Listar arquitecturas soportadas y salir
  --headers-only     Solo instalar headers en SDK (sin compilar librerías)
  --jobs=N           Paralelismo de compilación (por defecto: $(nproc))
  --clean            Limpiar builds previos antes de compilar
  --help             Mostrar esta ayuda

Variables de entorno:
  OSXCROSS_ROOT      Ruta a OSXCross (opcional, se auto-detecta por:
                     1. PATH: osxcross-conf, o64-clang, arm64-apple-darwin-clang
                     2. Gestores de paquetes: pacman, dpkg, rpm
                     3. Rutas estándar: /opt/osxcross, /usr/local/osxcross,
                        ~/osxcross, Homebrew, Nix, /home/linuxbrew, etc.)

Ejemplos:
  $0                           # Compila nativo + linux-arm64 (si hay toolchain)
  $0 --all                     # Compila todas las arquitecturas disponibles
  $0 --arch=linux-x86_64       # Solo nativo
  $0 --arch=apple-arm64 --jobs=8
  $0 --headers-only --arch=linux-x86_64,linux-arm64  # Solo headers
EOF
}

parse_args() {
    for arg in "$@"; do
        case "$arg" in
            --arch=*)
                IFS=',' read -ra SELECTED_ARCHS <<< "${arg#*=}"
                ;;
            --all)
                BUILD_ALL=true
                ;;
            --list)
                LIST_ONLY=true
                ;;
            --headers-only)
                HEADERS_ONLY=true
                ;;
            --jobs=*)
                JOBS="${arg#*=}"
                ;;
            --clean)
                CLEAN_BUILD=true
                ;;
            --help|-h)
                usage
                exit 0
                ;;
            *)
                fail "Opción desconocida: $arg"
                usage
                exit 1
                ;;
        esac
    done

    # Si --all, usar todas las arquitecturas disponibles
    if [[ "$BUILD_ALL" == true ]]; then
        SELECTED_ARCHS=()
        for arch in "${ALL_ARCHS[@]}"; do
            SELECTED_ARCHS+=("$arch")
        done
    fi

    # Si no se especificó nada, usar por defecto
    if [[ ${#SELECTED_ARCHS[@]} -eq 0 && "$LIST_ONLY" == false ]]; then
        SELECTED_ARCHS=("${DEFAULT_ARCHS[@]}")
    fi
}

# Instala headers de la API en sdk/include/<arch>/
# Copia TODA la estructura include/ manteniendo subdirectorios para API completa
install_sdk_headers() {
    local arch="$1"
    local dest="${SDK_DIR}/include/${arch}"
    mkdir -p "${dest}"

    # Copiar toda la estructura include/ recursivamente
    if [[ -d "${SCRIPT_DIR}/include" ]]; then
        # Usar rsync o cp -r para preservar estructura de directorios
        if have_cmd rsync; then
            rsync -a "${SCRIPT_DIR}/include/" "${dest}/"
        else
            cp -r "${SCRIPT_DIR}/include/"* "${dest}/"
        fi
        local count=$(find "${dest}" -name '*.h' -type f | wc -l)
        ok "headers → ${dest} (${count} headers)"
    else
        warn "No se encontró ${SCRIPT_DIR}/include/"
    fi
}

# Instala librerías por arquitectura (preserva symlinks .so, .so.0, .so.0.1.0)
install_sdk_libs() {
    local arch="$1"
    local src="$2"
    local dest="${SDK_DIR}/lib/${arch}"
    mkdir -p "${dest}"

    # Linux: .so* (incluye symlinks)  |  macOS: *.dylib
    shopt -s nullglob
    local copied=0
    for f in "${src}"/libtuxwarp.so* "${src}"/libtuxwarp*.dylib; do
        cp -P "${f}" "${dest}/" && copied=1
    done
    shopt -u nullglob

    # Verificar y crear symlinks si faltan (algunos sistemas no los preservan con cp -P)
    if [[ -f "${dest}/libtuxwarp.so.0.1.0" && ! -L "${dest}/libtuxwarp.so.0" ]]; then
        ln -sf libtuxwarp.so.0.1.0 "${dest}/libtuxwarp.so.0"
        ln -sf libtuxwarp.so.0 "${dest}/libtuxwarp.so"
    fi

    if [[ "${copied}" -eq 0 ]]; then
        fail "No se encontraron librerías en ${src}"
        return 1
    fi
    ok "librerías → ${dest}"
}

# Verifica si el compilador real está disponible para una arquitectura
check_compiler_available() {
    local arch="$1"
    case "$arch" in
        linux-x86_64)
            have_cmd cc || have_cmd gcc
            ;;
        linux-arm64)
            have_cmd aarch64-linux-gnu-gcc
            ;;
        linux-riscv64)
            have_cmd riscv64-linux-gnu-gcc || have_cmd riscv64-unknown-linux-gnu-gcc
            ;;
        apple-arm64|apple-x86_64)
            # Requiere OSXCross detectado
            osxcross_available >/dev/null 2>&1
            ;;
        *)
            return 1
            ;;
    esac
}

# Construye una arquitectura específica
build_arch() {
    local arch="$1"
    local config="${ARCH_CONFIG[$arch]}"
    IFS='|' read -r toolchain tests benchmark tools <<< "$config"

    # Verificar compilador real antes de intentar
    if ! check_compiler_available "$arch"; then
        warn "Compilador no disponible para ${arch} → omitiendo"
        return 1
    fi

    local build_path="${BUILD_DIR}/${arch}"
    local cmake_args=(
        -S . -B "${build_path}"
        -DCMAKE_BUILD_TYPE=RelWithDebInfo
        -DBUILD_TESTS="${tests}"
        -DBUILD_BENCHMARK="${benchmark}"
        -DBUILD_TOOLS="${tools}"
    )

    # Toolchain para cross-compilation
    if [[ "$toolchain" != "native" ]]; then
        cmake_args+=(-DCMAKE_TOOLCHAIN_FILE="${toolchain}")
        # OSXCross necesita OSXCROSS_ROOT
        if [[ "$arch" == apple-* ]]; then
            if ! osxcross_available; then
                warn "OSXCross no disponible → omitiendo ${arch}"
                return 1
            fi
            cmake_args+=(-DOSXCROSS_ROOT="${OSXCROSS_ROOT}")
        fi
    fi

    log "[${arch}] Configurando..."
    if ! cmake "${cmake_args[@]}"; then
        fail "Configuración CMake falló para ${arch}"
        return 1
    fi

    log "[${arch}] Compilando (${JOBS} jobs)..."
    if ! cmake --build "${build_path}" --parallel "${JOBS}"; then
        fail "Compilación falló para ${arch}"
        return 1
    fi

    # Tests solo en nativo
    if [[ "$arch" == "linux-x86_64" && "$tests" == "ON" ]]; then
        log "[${arch}] Ejecutando tests (ctest)..."
        ctest --test-dir "${build_path}" --output-on-failure
    fi

    # Instalar en SDK
    install_sdk_headers "${arch}"
    install_sdk_libs "${arch}" "${build_path}"
}

# Verifica si una arquitectura es compilar
can_build_arch() {
    local arch="$1"
    case "$arch" in
        linux-x86_64) return 0 ;;
        linux-arm64)
            # Disponible si existe el toolchain cmake O el compilador
            [[ -f "${TOOLCHAINS}/linux_arm64.cmake" ]] || have_cmd aarch64-linux-gnu-gcc
            ;;
        linux-riscv64)
            # Disponible si existe el toolchain cmake O el compilador cruzado
            [[ -f "${TOOLCHAINS}/linux_riscv64.cmake" ]] || \
                have_cmd riscv64-linux-gnu-gcc || have_cmd riscv64-unknown-linux-gnu-gcc
            ;;
        apple-arm64)
            # Disponible si existe el toolchain cmake O OSXCross
            [[ -f "${TOOLCHAINS}/apple_arm64.cmake" ]] || osxcross_available
            ;;
        apple-x86_64)
            # Disponible si existe el toolchain cmake O OSXCross
            [[ -f "${TOOLCHAINS}/apple_x86_64.cmake" ]] || osxcross_available
            ;;
        *) return 1 ;;
    esac
}

# --- Main --------------------------------------------------------------------
parse_args "$@"

if [[ "$LIST_ONLY" == true ]]; then
    echo "Arquitecturas soportadas:"
    for arch in "${ALL_ARCHS[@]}"; do
        if can_build_arch "$arch"; then
            echo "  ${arch}  ✓ (disponible)"
        else
            echo "  ${arch}  ✗ (requiere toolchain)"
        fi
    done
    exit 0
fi

# Validar arquitecturas seleccionadas
VALID_ARCHS=()
for arch in "${SELECTED_ARCHS[@]}"; do
    if [[ -z "${ARCH_CONFIG[$arch]:-}" ]]; then
        fail "Arquitectura desconocida: ${arch}"
        echo "Disponibles: ${!ARCH_CONFIG[*]}"
        exit 1
    fi
    if can_build_arch "$arch"; then
        VALID_ARCHS+=("$arch")
    else
        warn "Omitiendo ${arch} (toolchain no disponible)"
    fi
done

if [[ ${#VALID_ARCHS[@]} -eq 0 ]]; then
    fail "Ninguna arquitectura válida"
    exit 1
fi

# Modo solo headers: instalar y salir
if [[ "$HEADERS_ONLY" == true ]]; then
    log "libtuxwarp build-all v0.1.0 (modo --headers-only)"
    echo "  SDK_DIR       = ${SDK_DIR}"
    echo "  ARCHS         = ${VALID_ARCHS[*]}"
    echo
    
    if [[ "${CLEAN_BUILD:-false}" == true ]]; then
        log "Limpiando SDK previo..."
        rm -rf "${SDK_DIR}/include"
    fi
    
    mkdir -p "${SDK_DIR}/include"
    install_headers_only
    
    echo
    log "Headers instalados en SDK para: ${VALID_ARCHS[*]}"
    exit 0
fi

# Limpieza previa si se pidió
if [[ "${CLEAN_BUILD:-false}" == true ]]; then
    log "Limpiando builds previos..."
    rm -rf "${BUILD_DIR}"
    rm -rf "${SDK_DIR}/lib" "${SDK_DIR}/include"
fi

mkdir -p "${BUILD_DIR}" "${SDK_DIR}/lib" "${SDK_DIR}/include"

log "libtuxwarp build-all v0.1.0"
echo "  BUILD_DIR     = ${BUILD_DIR}"
echo "  SDK_DIR       = ${SDK_DIR}"
echo "  JOBS          = ${JOBS}"
echo "  ARCHS         = ${VALID_ARCHS[*]}"
echo "  OSXCROSS_ROOT = ${OSXCROSS_ROOT:-<no definido>}"
echo

# Compilar cada arquitectura (continuar si falla alguna)
BUILT_ARCHS=()
FAILED_ARCHS=()
for arch in "${VALID_ARCHS[@]}"; do
    if build_arch "$arch"; then
        BUILT_ARCHS+=("$arch")
    else
        FAILED_ARCHS+=("$arch")
    fi
done

# Resumen final
if [[ ${#BUILT_ARCHS[@]} -gt 0 ]]; then
    ok "Compiladas exitosamente: ${BUILT_ARCHS[*]}"
fi
if [[ ${#FAILED_ARCHS[@]} -gt 0 ]]; then
    warn "Fallaron (omitidas): ${FAILED_ARCHS[*]}"
fi

# --- Verificación final ----------------------------------------------------
log "Verificando SDK generado"
echo "Estructura SDK:"
find "${SDK_DIR}" -maxdepth 3 -type d | sed 's|^|  |' | sort
echo
echo "Headers por arquitectura:"
for arch in "${VALID_ARCHS[@]}"; do
    if [[ -d "${SDK_DIR}/include/${arch}" ]]; then
        count=$(find "${SDK_DIR}/include/${arch}" -name '*.h' | wc -l)
        echo "  include/${arch}/  (${count} headers)"
    fi
done
echo
echo "Librerías por arquitectura:"
for arch in "${VALID_ARCHS[@]}"; do
    if [[ -d "${SDK_DIR}/lib/${arch}" ]]; then
        find "${SDK_DIR}/lib/${arch}" -maxdepth 1 \( -name 'libtuxwarp*.so*' -o -name 'libtuxwarp*.dylib' \) \
            -printf '  lib/%f\n' 2>/dev/null || \
        find "${SDK_DIR}/lib/${arch}" -maxdepth 1 \( -name 'libtuxwarp*.so*' -o -name 'libtuxwarp*.dylib' \) \
            -exec echo '  lib/{}' \;
    fi
done

echo
log "Build completado para: ${VALID_ARCHS[*]}"