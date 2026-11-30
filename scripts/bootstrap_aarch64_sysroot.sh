#!/usr/bin/env bash
# =============================================================================
# bootstrap_aarch64_sysroot.sh — Aprovisiona las dependencias de compilación
#                               de libtuxwarp para TODAS las arquitecturas
# =============================================================================
# libtuxwarp se compila para cuatro arquitecturas:
#
#   linux_x86_64   host nativo (toolchain del sistema)
#   linux_arm64    compilación cruzada (aarch64-linux-gnu-gcc + sysroot)
#   apple_x86_64   macOS cruzado (osxcross + SDK de macOS)
#   apple_arm64    macOS Apple Silicon cruzado (osxcross + SDK)
#
# A diferencia del core, libtuxwarp NO usa dependencias de terceros: sólo
# necesita glibc, libm, libdl y pthreads, que aporta la propia toolchain
# (y el SDK de macOS en el caso de Apple).
#
# Este script detecta la distribución de Linux anfitriona y su gestor de
# paquetes, y aprovisiona lo que corresponde:
#
#   [native]      herramientas de build/empaquetado del host (linux_x86_64).
#   [linux_arm64] compilador cruzado aarch64 (glibc incluida). Sin
#                 dependencias de terceros: la toolchain del gestor nativo
#                 es todo el cierre necesario.
#   [apple]       verificación de osxcross + SDK de macOS. NO se autoinstala
#                 (paru no puede ejecutarse como root): se emiten los comandos.
#
# Gestores reconocidos: pacman (Arch/CachyOS), apt-get (Debian/Ubuntu),
# dnf (Fedora/RHEL), zypper (openSUSE), apk (Alpine).
#
# Uso:
#   sudo scripts/bootstrap_aarch64_sysroot.sh [opciones]
#
#   --target=all|native|linux_arm64|apple   (def. all)
#   -h | --help
#
# Variables de entorno opcionales:
#   SYSROOT       (def. /usr/aarch64-linux-gnu)
#   CROSS_PREFIX  (def. aarch64-linux-gnu)
#   OSXCROSS_ROOT raíz de la instalación de osxcross (autodetectada si falta)
#   TUXWARP_BOOTSTRAP_TARGET             equivalente a --target
#   TUXWARP_BOOTSTRAP_ALLOW_NONROOT=1    permite ejecutar sin root (CI; sólo
#                                      verificación, la instalación fallará)
# =============================================================================
set -euo pipefail

# --- Configuración ----------------------------------------------------------
SYSROOT="${SYSROOT:-/usr/aarch64-linux-gnu}"
CROSS_PREFIX="${CROSS_PREFIX:-aarch64-linux-gnu}"
TARGET="${TUXWARP_BOOTSTRAP_TARGET:-all}"

usage() { sed -n '2,43p' "$0"; }

while (( $# > 0 )); do
    case "$1" in
        --target=*) TARGET="${1#*=}" ;;
        --target)   shift; TARGET="${1:-}" ;;
        -h|--help)  usage; exit 0    ;;
        *) echo "ERROR: opción desconocida '$1' (usa --help)." >&2; exit 2 ;;
    esac
    shift
done
case "${TARGET}" in
    all|native|linux_arm64|apple) ;;
    *) echo "ERROR: --target inválido: '${TARGET}' (all|native|linux_arm64|apple)." >&2; exit 2 ;;
esac

# Cabeceras y sonames que deben quedar en el sysroot ARM64. Vacías: libtuxwarp
# no enlaza con librerías de terceros.
CROSS_HEADERS=()
CROSS_LIBS=()

# Dependencias de desarrollo nativas (linux_x86_64), verificadas con pkg-config.
# Vacías: libtuxwarp sólo necesita la libc del host.
NATIVE_PKGCONFIG=()

# Herramientas mínimas del host para configurar, compilar y empaquetar.
NATIVE_TOOLS=(cmake gcc make pkg-config git cpio bsdtar)

# --- Comprobaciones previas -------------------------------------------------
need_root=1
[[ "${TARGET}" == "apple" ]] && need_root=0
[[ -n "${TUXWARP_BOOTSTRAP_ALLOW_NONROOT:-}" ]] && need_root=0
if (( need_root )) && [[ ${EUID} -ne 0 ]]; then
    echo "ERROR: ejecuta este script como root (sudo)." >&2
    exit 1
fi

# --- Detección de la distribución y del gestor de paquetes ------------------
DISTRO_ID="unknown"
DISTRO_LIKE=""
DISTRO_NAME="distribución desconocida"

detect_distro() {
    if [[ -r /etc/os-release ]]; then
        # shellcheck disable=SC1091
        . /etc/os-release
        DISTRO_ID="${ID:-unknown}"
        DISTRO_LIKE="${ID_LIKE:-}"
        DISTRO_NAME="${PRETTY_NAME:-${ID:-unknown}}"
    elif command -v lsb_release >/dev/null 2>&1; then
        DISTRO_ID="$(lsb_release -si)"
        DISTRO_NAME="$(lsb_release -sd)"
    fi
}

detect_pkg_mgr() {
    local m
    for m in pacman apt-get dnf zypper apk; do
        if command -v "${m}" >/dev/null 2>&1; then
            printf '%s' "${m}"
            return 0
        fi
    done
    return 1
}

# ============================================================================
# [native] linux_x86_64 — dependencias del host
# ============================================================================

# Paquetes del host: herramientas de build/empaquetado. libtuxwarp no requiere
# cabeceras de desarrollo de terceros (sólo la libc del sistema).
native_pkgs() {
    case "${PKG_MGR}" in
        pacman)
            echo "base-devel cmake ninja pkgconf git cpio libarchive dpkg rpm-tools" ;;
        apt-get)
            echo "build-essential cmake ninja-build pkg-config git cpio libarchive-tools \
                  dpkg-dev rpm" ;;
        dnf)
            echo "gcc gcc-c++ make cmake ninja-build pkgconf-pkg-config git cpio \
                  libarchive rpm-build" ;;
        zypper)
            echo "gcc gcc-c++ make cmake ninja pkg-config git cpio libarchive \
                  rpm-build" ;;
        apk)
            echo "build-base cmake ninja pkgconf git cpio libarchive-tools" ;;
        *)  return 1 ;;
    esac
}

install_native() {
    local pkgs
    pkgs="$(native_pkgs)" || return 1
    echo ">> Dependencias del host (${PKG_MGR}): ${pkgs}"
    case "${PKG_MGR}" in
        pacman)  pacman -Sy --needed --noconfirm ${pkgs} ;;
        apt-get) apt-get update -qq && apt-get install -y --no-install-recommends ${pkgs} ;;
        dnf)     dnf install -y --setopt=install_weak_deps=False ${pkgs} ;;
        zypper)  zypper --non-interactive --no-recommends install ${pkgs} ;;
        apk)     apk add --no-cache ${pkgs} ;;
        *)       return 1 ;;
    esac
}

verify_native() {
    local rc=0 t p
    for t in "${NATIVE_TOOLS[@]}"; do
        if command -v "${t}" >/dev/null 2>&1; then
            echo "   OK     ${t}"
        else
            echo "   FALTA  ${t}"
            rc=1
        fi
    done
    for p in "${NATIVE_PKGCONFIG[@]}"; do
        if pkg-config --exists "${p}" 2>/dev/null; then
            echo "   OK     ${p} ($(pkg-config --modversion "${p}"))"
        else
            echo "   FALTA  ${p}"
            rc=1
        fi
    done
    # Herramientas de empaquetado de CPack (opcionales, habilitan DEB/RPM).
    for t in dpkg-deb rpmbuild; do
        if command -v "${t}" >/dev/null 2>&1; then
            echo "   OK     ${t} (empaquetado)"
        else
            echo "   AVISO  ${t} ausente: CPack omitirá ese formato"
        fi
    done
    return ${rc}
}

run_native() {
    echo
    echo "=== linux_x86_64 (host nativo) ==="
    if [[ -z "${PKG_MGR}" ]]; then
        echo ">> Sin gestor de paquetes reconocido; verificación solamente." >&2
    else
        install_native || echo ">> AVISO: la instalación con '${PKG_MGR}' falló." >&2
    fi
    echo ">> Verificación de dependencias nativas:"
    verify_native
}

# ============================================================================
# [linux_arm64] — sysroot de compilación cruzada
# ============================================================================

# Verifica lo que libtuxwarp realmente necesita para linux_arm64: el compilador
# cruzado (que arrastra la glibc aarch64) y, si hubiera, las cabeceras/sonames
# de terceros listados en CROSS_HEADERS/CROSS_LIBS (vacías en este proyecto).
verify_sysroot() {
    local rc=0 h l
    if command -v "${CROSS_PREFIX}-gcc" >/dev/null 2>&1; then
        echo "   OK     ${CROSS_PREFIX}-gcc ($(${CROSS_PREFIX}-gcc -dumpversion))"
    else
        echo "   FALTA  ${CROSS_PREFIX}-gcc"
        rc=1
    fi
    for h in "${CROSS_HEADERS[@]}"; do
        if [[ -e "${SYSROOT}/include/${h}" ]]; then
            echo "   OK     ${h}"
        else
            echo "   FALTA  ${h}"
            rc=1
        fi
    done
    for l in "${CROSS_LIBS[@]}"; do
        if [[ -e "${SYSROOT}/usr/lib/${l}" ]]; then
            echo "   OK     ${l}"
        else
            echo "   FALTA  ${l}"
            rc=1
        fi
    done
    return ${rc}
}

# --- Nivel 1: gestor de paquetes nativo -------------------------------------
cross_toolchain_pkgs() {
    case "${PKG_MGR}" in
        pacman)  echo "aarch64-linux-gnu-gcc" ;;
        apt-get) echo "gcc-aarch64-linux-gnu libc6-dev-arm64-cross" ;;
        dnf)     echo "gcc-aarch64-linux-gnu glibc-devel.aarch64" ;;
        zypper)  echo "cross-aarch64-gcc cross-aarch64-glibc-devel" ;;
        apk)     echo "gcc-aarch64" ;;
        *)       return 1 ;;
    esac
}

install_cross_toolchain() {
    local pkgs
    pkgs="$(cross_toolchain_pkgs)" || return 1
    echo ">> Compilador cruzado (${PKG_MGR}): ${pkgs}"
    case "${PKG_MGR}" in
        pacman)  pacman -Sy --needed --noconfirm ${pkgs} ;;
        apt-get) apt-get update -qq && apt-get install -y --no-install-recommends ${pkgs} ;;
        dnf)     dnf install -y --setopt=install_weak_deps=False ${pkgs} ;;
        zypper)  zypper --non-interactive --no-recommends install ${pkgs} ;;
        apk)     apk add --no-cache ${pkgs} ;;
        *)       return 1 ;;
    esac
    command -v "${CROSS_PREFIX}-gcc" >/dev/null 2>&1
}

run_linux_arm64() {
    echo
    echo "=== linux_arm64 (compilación cruzada) ==="
    if [[ -z "${PKG_MGR}" ]]; then
        echo "ERROR: no se reconoce el gestor de paquetes de '${DISTRO_NAME}'." >&2
        echo "       Instala manualmente el compilador cruzado '${CROSS_PREFIX}-gcc'." >&2
        return 1
    fi

    # libtuxwarp no usa dependencias de terceros: la toolchain cruzada (glibc
    # incluida) es todo el cierre. No hay cabeceras ni sonames que completar.
    echo ">> libtuxwarp no usa dependencias de terceros; basta la toolchain cruzada."

    if ! install_cross_toolchain; then
        echo "ERROR: no se pudo instalar el compilador cruzado vía '${PKG_MGR}'." >&2
        return 1
    fi
    echo ">> Compilador cruzado disponible: $(command -v "${CROSS_PREFIX}-gcc")"

    echo ">> Verificación del sysroot ARM64:"
    if ! verify_sysroot; then
        echo ">> Sysroot incompleto: revisa las entradas FALTA de arriba." >&2
        return 1
    fi
    echo ">> Sysroot ARM64 listo (toolchain cruzada; sin dependencias de terceros)."
    return 0
}

# ============================================================================
# [apple] — verificación de osxcross + SDK de macOS (no se autoinstala)
# ============================================================================
OSXCROSS_CANDIDATES=(/usr/local/osxcross /opt/osxcross /usr/osxcross)

find_osxcross_root() {
    local r
    if [[ -n "${OSXCROSS_ROOT:-}" && -d "${OSXCROSS_ROOT}" ]]; then
        printf '%s' "${OSXCROSS_ROOT}"
        return 0
    fi
    for r in "${OSXCROSS_CANDIDATES[@]}"; do
        if [[ -d "${r}/target/bin" ]]; then
            printf '%s' "${r}"
            return 0
        fi
    done
    return 1
}

apple_hint() {
    cat <<'EOF'
   Pasos Apple/macOS (ejecutar como tu USUARIO normal, NO con sudo):
     paru -S osxcross-git        # o: yay -S osxcross-git
     # El paquete AUR descarga el SDK de macOS (acepta la licencia de Apple).
     export OSXCROSS_ROOT=/usr/local/osxcross    # ajusta a la ruta real
     # libtuxwarp no usa dependencias de terceros: el SDK de Apple basta
     # (aporta libSystem con libc/libm/pthreads); no hay libs que añadir.
     cmake --build build --target build_apple_arm64
     cmake --build build --target build_apple_x86_64
EOF
}

verify_apple() {
    local root sdk c rc=0 found=0
    if ! root="$(find_osxcross_root)"; then
        echo "   FALTA  osxcross (define OSXCROSS_ROOT=/ruta/a/osxcross)"
        apple_hint
        return 1
    fi
    echo "   OK     osxcross en ${root}"
    sdk="$(compgen -G "${root}/target/SDK/MacOSX*.sdk" | head -n1 || true)"
    if [[ -n "${sdk}" ]]; then
        echo "   OK     SDK: $(basename "${sdk}")"
    else
        echo "   FALTA  SDK de macOS en ${root}/target/SDK"
        rc=1
    fi
    for c in arm64 x86_64; do
        if compgen -G "${root}/target/bin/${c}-apple-darwin*-clang" >/dev/null 2>&1; then
            echo "   OK     compilador ${c}-apple-darwin"
            found=1
        else
            echo "   FALTA  compilador ${c}-apple-darwin"
            rc=1
        fi
    done
    (( found )) || rc=1
    apple_hint
    return ${rc}
}

run_apple() {
    echo
    echo "=== apple_x86_64 / apple_arm64 (macOS cruzado) ==="
    echo ">> Verificación de la cadena osxcross:"
    verify_apple
}

# ============================================================================
# Orquestación
# ============================================================================
detect_distro
if ! PKG_MGR="$(detect_pkg_mgr)"; then
    PKG_MGR=""
fi

echo ">> Distribución   : ${DISTRO_NAME} (ID=${DISTRO_ID}${DISTRO_LIKE:+, ID_LIKE=${DISTRO_LIKE}})"
echo ">> Gestor paquetes: ${PKG_MGR:-ninguno}"
echo ">> Objetivo       : ${TARGET}"
echo ">> Sysroot        : ${SYSROOT}"

overall=0
st_native="omitido"
st_arm="omitido"
st_apple="omitido"

case "${TARGET}" in
    all)
        if run_native; then st_native="OK"; else st_native="FALTA"; overall=1; fi
        if run_linux_arm64; then st_arm="OK"; else st_arm="FALTA"; overall=1; fi
        # Apple es sólo verificación: el script no puede autoinstalarlo, así que
        # su ausencia no invalida la corrida (queda como pendiente manual).
        if run_apple; then st_apple="OK"; else st_apple="PENDIENTE (manual)"; fi
        ;;
    native)
        if run_native; then st_native="OK"; else st_native="FALTA"; overall=1; fi
        ;;
    linux_arm64)
        if run_linux_arm64; then st_arm="OK"; else st_arm="FALTA"; overall=1; fi
        ;;
    apple)
        if run_apple; then st_apple="OK"; else st_apple="FALTA"; overall=1; fi
        ;;
esac

echo
echo "================= Resumen de aprovisionamiento ================="
printf '  linux_x86_64 (host)      : %s\n' "${st_native}"
printf '  linux_arm64  (cruzado)   : %s\n' "${st_arm}"
printf '  apple_*      (macOS)     : %s\n' "${st_apple}"
echo "==============================================================="
if (( overall )); then
    echo ">> Hay arquitecturas sin cubrir; revisa los mensajes de arriba." >&2
    exit 1
fi
if [[ "${st_apple}" == PENDIENTE* ]]; then
    echo ">> Apple queda pendiente de acción manual (osxcross + SDK); ver comandos arriba."
fi
echo ">> Todas las arquitecturas solicitadas están listas."
exit 0
