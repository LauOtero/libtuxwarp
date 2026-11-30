#!/usr/bin/env python3
"""MCP Server — TuxHubble 0.1.0

Servidor stdio JSON-RPC 2.0 para el proyecto TuxHubble
(Mojo daemon + libtuxhubble.so C library + sdk FFI).

Herramientas expuestas:
  • mojo_version    — Versión toolchain Mojo
  • mojo_build      — Compilar src/main.mojo → build/bin/tuxhubble
  • mojo_fmt        — Formatear fuentes Mojo
  • mojo_check      — Análisis estático (lint) de fuentes Mojo
  • mojo_test       — Ejecutar tests unitarios
  • mojo_run        — Compilar y ejecutar el binario
  • mojo_doc        — Generar documentación API
  • c_lib_build     — Construir libtuxhubble.so con CMake
  • c_lib_clean     — Limpiar builds de C
  • env_check       — Diagnóstico completo del entorno Pixi/Mojo/FFmpeg
  • project_info    — Estructura y estado del proyecto
  • device_tree_probe — Lectura de /proc/device-tree para perfil HW
  • sysinfo_probe   — Métricas de sistema (CPU, RAM, presión)
  • ffmpeg_probe    — Detección de backend FFmpeg disponible
  • config_read     — Leer/validar tuxhubble.toml
  • hardware_profiles — Listar perfiles de hardware definidos
  • make_all        — Ejecutar 'make all' completo
  • make_clean      — Ejecutar 'make clean'
  • install         — Ejecutar scripts/install.sh
"""

from __future__ import annotations

import argparse
import asyncio
import json
import os
import re
import shutil
import sys
import time
from pathlib import Path
from typing import Any, Optional

# ═══════════════════════════════════════════════════════════════════
# Constantes globales del proyecto
# ═══════════════════════════════════════════════════════════════════

PROJECT_NAME = "tuxhubble"
VERSION_MAJOR = 0
VERSION_MINOR = 1
VERSION_PATCH = 0
VERSION = f"{VERSION_MAJOR}.{VERSION_MINOR}.{VERSION_PATCH}"

# Rutas relativas al workspace
WORKSPACE_SUBDIRS = {
    "src": "src",                     # Mojo daemon sources
    "lib": "libtuxhubble",            # C shared library
    "sdk": "sdk",                     # SDK FFI bindings
    "scripts": "scripts",             # Scripts utilitarios
    "tests": "tests",                 # Tests Python
    "build": "build",                 # Outputs de build
    "dist": "dist",                   # Paquetes de distribución
}

ARTIFACT_PATHS = [
    "build/bin/tuxhubble",          # Binario daemon
    "build/lib/libtuxhubble.so",    # Librería compartida
    "build/include/libtuxhubble.h", # Headers públicos
]

# Herramientas no aplicables en este proyecto (solo Mojo/C cámara)
_UNAVAILABLE_TOOLS: set[str] = {
    "clang-format", "clang-tidy", "valgrind", "pahole",
    "tshark", "docker", "doxygen", "tcpdump",
    "mojo-debug", "mojo_precompile",              # No implementadas; stub
}

# Caché TTL en segundos
_CACHE_TTL: int = int(os.environ.get("TRT_CACHE_TTL", "3600"))

# Timeout por comando en segundos
_DEFAULT_TIMEOUT: int = int(os.environ.get("TRT_TIMEOUT", "900"))

# Nivel de log
_LOG_LEVEL: str = os.environ.get("TRT_LOG_LEVEL", "info")
_LOG_LEVELS: dict[str, int] = {"debug": 0, "info": 1, "warn": 2, "error": 3}

# ═══════════════════════════════════════════════════════════════════
# Utilidades
# ═══════════════════════════════════════════════════════════════════

def _log(level: str, msg: str) -> None:
    if _LOG_LEVELS.get(level, 1) >= _LOG_LEVELS.get(_LOG_LEVEL, 1):
        print(f"[{level.upper()}] {msg}", file=sys.stderr, flush=True)


def _unavailable(reason: str) -> dict[str, Any]:
    return {
        "isError": True,
        "content": [{"type": "text", "text": reason}],
    }


def _ok(result: Any) -> dict[str, Any]:
    return {"isError": False, "content": [{"type": "text", "text": result}]}


def _json_result(data: Any) -> dict[str, Any]:
    return {"isError": False, "content": [{"type": "text", "text": json.dumps(data, indent=2, ensure_ascii=False)}]}


async def run_bash(
    cmd: str,
    timeout: int = _DEFAULT_TIMEOUT,
    cwd: Optional[Path] = None,
    env_extra: Optional[dict[str, str]] = None,
    capture_stderr: bool = True,
) -> tuple[int, str, str]:
    """Ejecuta un comando shell de forma asíncrona con timeout."""
    full_env = {**os.environ, **(env_extra or {})}
    proc = await asyncio.create_subprocess_shell(
        cmd,
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.PIPE,
        cwd=str(cwd) if cwd else None,
        env=full_env,
    )
    try:
        stdout_bytes, stderr_bytes = await asyncio.wait_for(proc.communicate(), timeout=timeout)
        return (
            proc.returncode or 0,
            stdout_bytes.decode("utf-8", errors="replace"),
            stderr_bytes.decode("utf-8", errors="replace") if capture_stderr else "",
        )
    except asyncio.TimeoutError:
        proc.kill()
        return (-1, "", f"TIMEOUT after {timeout}s: {cmd[:120]}")


def q(s: str) -> str:
    """Escape seguro para pasar strings al shell."""
    return s.replace("'", "'\\''")


# ═══════════════════════════════════════════════════════════════════
# Clase Project: centraliza todas las rutas
# ═══════════════════════════════════════════════════════════════════

class Project:
    def __init__(self, root: str):
        self.root = Path(root).resolve()
        # Solo workspace tuxhubble
        if self.root.name == "tuxhubble":
            self.repo_root = self.root.parent
        else:
            self.repo_root = self.root
        # Paths internos
        self.src_dir    = self.root / "src"
        self.lib_dir    = self.root / "libtuxhubble"
        self.sdk_dir    = self.root / "sdk"
        self.scripts_dir = self.root / "scripts"
        self.tests_dir  = self.root / "tests"
        self.build_dir  = self.root / "build"
        self.lib_build_dir = self.build_dir / "lib-tuxhubble"
        self.config_file = self.scripts_dir / "tuxhubble.toml"
        self.install_sh  = self.scripts_dir / "install.sh"
        self.detect_ffmpeg_sh = self.scripts_dir / "detect_ffmpeg_backend.sh"
        # Pixi venv (la ruta correcta es envs/default, NO .venv)
        self.pixi_envs = self.root / ".pixi" / "envs"
        self.pixi_venv_python: Optional[Path] = None
        self.find_pixi_python()

    # ── pixi Python detection ──────────────────────────────────────
    def find_pixi_python(self) -> None:
        """Busca el interprete Python dentro de .pixi/envs/default/."""
        candidates: list[Path] = []
        # Prioridad 1: path directo según mcp.json
        direct = self.root / ".pixi" / "envs" / "default" / "bin" / "python"
        if direct.exists():
            candidates.append(direct)
        # Prioridad 2: buscar cualquier python en .pixi/envs/*/bin/
        if self.pixi_envs.is_dir():
            for p in sorted(self.pixi_envs.iterdir()):
                py = p / "bin" / "python"
                if py.exists() and py not in candidates:
                    candidates.append(py)
        # Prioridad 3: sistémico
        sys_py = Path("/usr/bin/python3")
        if sys_py.exists() and sys_py not in candidates:
            candidates.append(sys_py)
        self.python_bin = str(candidates[0]) if candidates else ""

    @property
    def has_python(self) -> bool:
        return bool(self.python_bin) and Path(self.python_bin).is_file()

    # ── Mojo binary ────────────────────────────────────────────────
    def find_mojo_bin(self) -> Optional[str]:
        """Retorna la ruta al binario mojo más cercano."""
        candidates: list[Path] = []
        if self.has_python:
            # El mojo está en el mismo directorio bin/ que el python:
            #   <env>/bin/python  →  <env>/bin/mojo
            mb = Path(self.python_bin).parent / "mojo"
            if mb.exists():
                candidates.append(mb)
        # PATH fallback
        found = shutil.which("mojo")
        if found:
            candidates.append(Path(found))
        return str(candidates[0]) if candidates else None

    @property
    def mojo_bin(self) -> Optional[str]:
        return self.find_mojo_bin()

    # ── Paths de artefactos ────────────────────────────────────────
    @property
    def binary_path(self) -> str:
        return str(self.build_dir / "bin" / "tuxhubble")

    @property
    def lib_path(self) -> str:
        # Intentar build/lib primero (Makefile), luego build/lib-tuxhubble
        alt = self.build_dir / "lib" / "libtuxhubble.so"
        if alt.exists():
            return str(alt)
        alt2 = self.lib_build_dir / "libtuxhubble.so"
        if alt2.exists():
            return str(alt2)
        # ldconfig fallback
        which_lib = shutil.which("libtuxhubble.so")
        if which_lib:
            return which_lib
        return ""

    @property
    def has_binary(self) -> bool:
        return Path(self.binary_path).is_file()

    @property
    def has_c_lib(self) -> bool:
        return bool(self.lib_path)

    # ── Platform info (rápido) ─────────────────────────────────────
    def get_platform_info(self) -> dict[str, Any]:
        """Información básica de plataforma sin llamadas costosas."""
        info: dict[str, Any] = {}
        # Arquitectura
        info["arch"] = os.uname().machine
        # Device-tree
        dt_compat = ""
        dt_model = ""
        for p in ("/proc/device-tree/compatible", "/proc/device-tree/model"):
            try:
                val = Path(p).read_text(errors="replace").strip()
                if "compatible" in p:
                    dt_compat = val
                else:
                    dt_model = val
            except Exception:
                pass
        info["device_tree_compatible"] = dt_compat
        info["device_tree_model"] = dt_model
        # CPU
        nprocs = 1
        try:
            online = Path("/sys/devices/system/cpu/online").read_text().strip()
            spans = online.split(",")
            count = 0
            for s in spans:
                s = s.strip()
                if "-" in s:
                    a, b = s.split("-")
                    count += int(b) - int(a) + 1
                elif s.isdigit():
                    count += 1
            nprocs = max(count, 1)
        except Exception:
            pass
        info["nprocs"] = nprocs
        # Memoria
        mem_total_kb = 0
        mem_avail_kb = 0
        try:
            text = Path("/proc/meminfo").read_text()
            for line in text.splitlines():
                parts = line.split()
                if parts[0] == "MemTotal:" and len(parts) >= 2:
                    mem_total_kb = int(parts[1])
                elif parts[0] == "MemAvailable:" and len(parts) >= 2:
                    mem_avail_kb = int(parts[1])
        except Exception:
            pass
        info["mem_total_mb"] = mem_total_kb // 1024
        info["mem_available_mb"] = mem_avail_kb // 1024
        # Pression memoria
        press = 0.0
        try:
            pfile = Path("/proc/pressure/memory")
            for line in pfile.read_text().splitlines():
                if line.startswith("avg10"):
                    press = float(line.split()[1])
                    break
        except Exception:
            pass
        info["memory_pressure_avg10"] = press
        # Hardware devices
        info["has_nvidia"] = Path("/dev/nvidiactl").exists()
        info["has_dri_render"] = Path("/dev/dri/renderD128").exists()
        info["video_devices"] = sorted(str(p) for p in Path("/dev").glob("video*"))
        return info


# ═══════════════════════════════════════════════════════════════════
# Cache
# ═══════════════════════════════════════════════════════════════════

_cache: dict[str, tuple[float, Any]] = {}
_cache_lock = asyncio.Lock()


async def cached_get(key: str, ttl: int = _CACHE_TTL, factory=None):
    """Obtiene valor del cache o lo calcula con factory()."""
    async with _cache_lock:
        ts, val = _cache.get(key, (0, None))
        if val is not None and (time.time() - ts) < ttl:
            return val
    if factory is None:
        return None
    val = await factory()
    async with _cache_lock:
        _cache[key] = (time.time(), val)
    return val


# ═══════════════════════════════════════════════════════════════════
# Handlers de herramientas
# ═══════════════════════════════════════════════════════════════════

async def handle_mojo_version(project: Project) -> dict[str, Any]:
    bin_path = project.mojo_bin
    if not bin_path:
        return _unavailable("mojo binary no encontrado en PATH ni en .pixi/envs/")
    code, out, err = await run_bash(f"{q(bin_path)} --version")
    version_str = out.strip() or err.strip()
    return _json_result({"toolchain": "mojo", "version_raw": version_str})


async def handle_env_check(project: Project, _args: dict) -> dict[str, Any]:
    """Diagnóstico completo del entorno."""
    info = project.get_platform_info()
    info["project_root"] = str(project.root)
    info["repo_root"] = str(project.repo_root)
    info["python_bin"] = project.python_bin
    info["mojo_bin"] = project.mojo_bin
    info["has_binary"] = project.has_binary
    info["has_c_lib"] = project.has_c_lib
    info["c_lib_path"] = project.lib_path
    info["config_file"] = str(project.config_file)
    info["config_exists"] = project.config_file.exists()

    # Pixi check
    pixi_ok = (project.pixi_envs / "default" / "bin" / "python").exists()
    info["pixi_env_ok"] = pixi_ok

    # Sistema
    for dep in ["cmake", "gcc", "g++", "pkg-config"]:
        info[f"dep_{dep}"] = bool(shutil.which(dep))

    # FFmpeg pkg-config
    rc, out, _ = await run_bash(
        "pkg-config --modversion libavcodec libavutil libavformat libswscale 2>/dev/null"
    )
    info["ffmpeg_versions"] = out.strip() if rc == 0 else "NOT FOUND"

    # CUDA (si aplica)
    info["cuda_nvcc"] = bool(shutil.which("nvcc"))

    return _json_result(info)


async def handle_project_info(_project: Project, _args: dict) -> dict[str, Any]:
    """Estructura del proyecto y estado de artefactos."""
    root = Path(_project.root)
    result: dict[str, Any] = {
        "name": PROJECT_NAME,
        "version": VERSION,
        "workspace": str(root),
        "dirs": {},
        "artifacts": {},
    }
    for name, rel in WORKSPACE_SUBDIRS.items():
        p = root / rel
        result["dirs"][name] = {
            "path": str(p),
            "exists": p.is_dir(),
            "file_count": sum(1 for _ in p.rglob("*") if _.is_file()) if p.is_dir() else 0,
        }
    for art in ARTIFACT_PATHS:
        p = root / art
        result["artifacts"][art] = {
            "exists": p.is_file(),
            "size_bytes": p.stat().st_size if p.is_file() else 0,
        }
    # Archivos Mojo principales
    mojo_files = sorted(str(p.relative_to(root)) for p in root.glob("src/**/*.mojo")) if root.joinpath("src").is_dir() else []
    result["mojo_sources"] = mojo_files
    # Archivos C de libtuxhubble
    c_files = sorted(str(p.relative_to(root)) for p in root.glob("libtuxhubble/src/**/*.c")) if root.joinpath("libtuxhubble").is_dir() else []
    result["c_sources"] = c_files
    # SDK FFI
    sdk_files = sorted(str(p.relative_to(root)) for p in root.glob("sdk/**/*.mojo")) if root.joinpath("sdk").is_dir() else []
    result["sdk_files"] = sdk_files
    return _json_result(result)


async def handle_device_tree_probe(_project: Project, _args: dict) -> dict[str, Any]:
    """Lee /proc/device-tree para identificar SOC/plataforma."""
    result: dict[str, Any] = {}
    for fname in ("compatible", "model", "serial-number"):
        p = Path(f"/proc/device-tree/{fname}")
        try:
            raw = p.read_text(errors="replace").strip()
            result[fname] = raw.replace("\x00", "").strip()
        except Exception as e:
            result[fname] = f"ERR: {e}"
    # cpuinfo
    cpuinfo = {}
    try:
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            if ":" in line:
                k, _, v = line.partition(":")
                cpuinfo[k.strip()] = v.strip()
    except Exception as e:
        cpuinfo["error"] = str(e)
    result["cpuinfo"] = cpuinfo
    # Matches de plataforma
    compat_str = result.get("compatible", "")
    platform_map = {
        "rk3588":  {"vendor": "Rockchip",   "soc": "RK3588",  "profile": "HIGH"},
        "rk3576":  {"vendor": "Rockchip",   "soc": "RK3576",  "profile": "HIGH"},
        "rk3568":  {"vendor": "Rockchip",   "soc": "RK3568",  "profile": "MEDIUM"},
        "rk3399":  {"vendor": "Rockchip",   "soc": "RK3399",  "profile": "MEDIUM"},
        "sun50i":  {"vendor": "Allwinner",  "soc": "H618",    "profile": "LOW"},
        "bcm2712": {"vendor": "Broadcom",   "soc": "BCM2712", "profile": "HIGH"},
        "bcm2711": {"vendor": "Broadcom",   "soc": "BCM2711", "profile": "MEDIUM"},
    }
    detected_profile = None
    for key, prof in platform_map.items():
        if key in compat_str.lower():
            detected_profile = prof
            break
    result["detected_profile"] = detected_profile or {"vendor": "Unknown", "soc": "generic", "profile": "MEDIUM"}
    return _json_result(result)


async def handle_sysinfo_probe(_project: Project, _args: dict) -> dict[str, Any]:
    """Métricas de sistema en tiempo real."""
    info = _project.get_platform_info()
    # Load average
    try:
        ua = Path("/proc/loadavg").read_text().split()
        info["load_avg_1"] = float(ua[0])
        info["load_avg_5"] = float(ua[1])
        info["load_avg_15"] = float(ua[2])
    except Exception:
        info["load_avg"] = None
    # Temperature (varía por platform)
    temps = {}
    for thermal_zone in Path("/sys/class/thermal").glob("thermal_zone*"):
        try:
            type_f = thermal_zone / "type"
            temp_f = thermal_zone / "temp"
            if type_f.exists() and temp_f.exists():
                t_name = type_f.read_text().strip()
                t_val = int(temp_f.read_text().strip()) / 1000.0
                temps[t_name] = t_val
        except Exception:
            pass
    info["temperatures"] = temps
    return _json_result(info)


async def handle_ffmpeg_probe(_project: Project, _args: dict) -> dict[str, Any]:
    """Detecta backend FFmpeg disponible en el sistema."""
    result: dict[str, Any] = {}
    # pkg-config
    rc, out, _ = await run_bash("pkg-config --list-all 2>/dev/null | grep -i av")
    result["pkgconfig_av_libraries"] = out.strip().splitlines() if out.strip() else []

    # ffmpeg binary
    rc2, out2, _ = await run_bash("ffmpeg -version 2>&1 | head -5")
    result["ffmpeg_version"] = out2.strip() if rc2 == 0 else "not installed"

    # Hardware accel providers
    accel_providers = []
    for probe in [("vaapi", "ff_hwaccel_vaapi"), ("nvdec", "ff_hwaccel_cuda"),
                   ("rkmpp", "ff_hwaccel_rkmpp"), ("cedrus", "ff_hwaccel_cedrus"),
                   ("rpi", "ff_hwaccel_rpicuda")]:
        # El comando imprime "yes" o "no" en stdout
        _, out_a, _ = await run_bash(
            f"ffmpeg -hwaccels 2>&1 | grep -qi '{probe[0]}' && echo yes || echo no"
        )
        if "yes" in out_a.lower():
            accel_providers.append(probe[0])
    result["available_hwaccels"] = accel_providers

    # Detectar usando script del proyecto
    rc_s, out_s, _ = await run_bash(
        f"bash {q(str(_project.detect_ffmpeg_sh))} 2>/dev/null"
    )
    result["project_detection"] = out_s.strip() if rc_s == 0 else "script failed"

    return _json_result(result)


async def handle_config_read(_project: Project, _args: dict) -> dict[str, Any]:
    """Lee y estructura tuxhubble.toml."""
    cfg_path = _project.config_file
    if not cfg_path.exists():
        return _unavailable(f"Config file not found: {cfg_path}")
    content = cfg_path.read_text()
    # Parsear secciones simples (no requiere toml parser externo)
    sections: dict[str, dict[str, str]] = {}
    current_section = "global"
    for line in content.splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        m = re.match(r"^\[(.+)\]$", stripped)
        if m:
            current_section = m.group(1).strip()
            sections[current_section] = {}
            continue
        if "=" in stripped and current_section in sections:
            key, _, val = stripped.partition("=")
            sections[current_section][key.strip()] = val.strip().strip('"').strip("'")
    return _json_result({"path": str(cfg_path), "sections": sections})


async def handle_hardware_profiles(_project: Project, _args: dict) -> dict[str, Any]:
    """Extrae los perfiles de hardware desde tuxhubble.toml."""
    cfg_path = _project.config_file
    if not cfg_path.exists():
        return _unavailable(f"Config file not found: {cfg_path}")
    content = cfg_path.read_text()
    profiles: dict[str, dict[str, str]] = {}
    current_profile = None
    in_profiles_section = False
    for line in content.splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if stripped == "[hardware_profiles]":
            in_profiles_section = True
            continue
        if stripped.startswith("[hardware_profiles."):
            m = re.match(r"\[hardware_profiles\.(\w+)\]", stripped)
            if m:
                current_profile = m.group(1)
                profiles[current_profile] = {}
            continue
        if stripped.startswith("["):
            in_profiles_section = False
            current_profile = None
            continue
        if in_profiles_section and current_profile and "=" in stripped:
            key, _, val = stripped.partition("=")
            profiles[current_profile][key.strip()] = val.strip().strip('"').strip("'")
    return _json_result(profiles)


async def handle_mojo_build(project: Project, args: dict) -> dict[str, Any]:
    variant = args.get("variant", "release")
    mb = project.mojo_bin
    if not mb:
        return _unavailable("mojo binary not found in PATH or .pixi/envs/")
    src = str(project.src_dir / "main.mojo")
    out = project.binary_path
    extra_args = args.get("extra_flags") or []
    cmd_parts = [mb, "build", src, "-o", out, "-I", str(project.src_dir)]
    if variant:
        cmd_parts += ["--variant", variant]
    cmd_parts += extra_args
    code, out_text, err_text = await run_bash(" ".join(f"{q(p)}" for p in cmd_parts))
    success = (code == 0)
    result = {
        "success": success,
        "exit_code": code,
        "stdout": out_text[-4000:],
        "stderr": err_text[-2000:],
        "binary_path": out,
        "binary_exists": Path(out).is_file(),
        "variant": variant,
    }
    return _json_result(result)


async def handle_mojo_fmt(project: Project, _args: dict) -> dict[str, Any]:
    mb = project.mojo_bin
    if not mb:
        return _unavailable("mojo binary not found")
    src_dir = str(project.src_dir)
    code, out_text, err_text = await run_bash(f"{q(mb)} format {q(src_dir)} --in-place")
    total_files = sum(1 for _ in project.src_dir.rglob("*.mojo"))
    return _json_result({
        "success": code == 0,
        "files_scanned": total_files,
        "stdout": out_text[-2000:],
        "stderr": err_text[-1000:],
    })


async def handle_mojo_check(project: Project, _args: dict) -> dict[str, Any]:
    mb = project.mojo_bin
    if not mb:
        return _unavailable("mojo binary not found")
    src_dir = str(project.src_dir)
    cmd = f"{q(mb)} check {q(src_dir)} --allow=no-unused-imports"
    code, out_text, err_text = await run_bash(cmd)
    warnings = [l for l in out_text.splitlines() if "warning" in l.lower()]
    errors = [l for l in err_text.splitlines() if "error" in l.lower()]
    return _json_result({
        "success": code == 0,
        "warnings": warnings[:50],
        "errors": errors[:50],
        "raw_stdout": out_text[-3000:],
        "raw_stderr": err_text[-2000:],
    })


async def handle_mojo_test(project: Project, _args: dict) -> dict[str, Any]:
    results = {"mojo_tests": {}, "python_tests": {}}
    # Mojo tests
    mb = project.mojo_bin
    if mb and (project.src_dir / "test").is_dir():
        code, out_t, err_t = await run_bash(f"{q(mb)} test {q(str(project.src_dir))}")
        results["mojo_tests"] = {"exit_code": code, "stdout": out_t[-2000:], "stderr": err_t[-1000:]}
    # Python tests (tests/unit/, tests/integration/)
    py = project.python_bin or shutil.which("python3") or "python3"
    for test_dir in ["tests/unit", "tests/integration", "tests/hardware", "tests/benchmark"]:
        td = project.tests_dir / test_dir
        if not td.is_dir():
            continue
        tests = sorted(td.glob("test_*.py"))
        if not tests:
            continue
        passed, failed = 0, 0
        details = []
        for tp in tests:
            tc, tout, terr = await run_bash(f"{q(py)} -m pytest {q(str(tp))} -v --tb=short 2>&1")
            if tc == 0:
                passed += 1
            else:
                failed += 1
            details.append({"file": tp.name, "exit_code": tc, "output": (tout + terr)[-1000:]})
        results["python_tests"][test_dir] = {"passed": passed, "failed": failed, "details": details}
    total_passed = sum(v["passed"] for v in results["python_tests"].values())
    total_failed = sum(v["failed"] for v in results["python_tests"].values())
    results["summary"] = {"total_passed": total_passed, "total_failed": total_failed}
    return _json_result(results)


async def handle_mojo_run(project: Project, args: dict) -> dict[str, Any]:
    variant = args.get("variant", "release")
    config_path = args.get("config_path", str(project.config_file))
    # Primero build
    build_result = await handle_mojo_build(project, {"variant": variant})
    # Guard: si el build devolvió _unavailable (no JSON), propagar tal cual
    if build_result.get("isError"):
        return build_result
    try:
        build_data = json.loads(build_result["content"][0]["text"])
    except (KeyError, json.JSONDecodeError) as exc:
        return _unavailable(f"mojo_build produced unexpected output: {exc}")
    if not build_data.get("success", False):
        return _unavailable("mojo_build failed; see build output above")
    bin_path = project.binary_path
    ld_lib_path = str(project.build_dir / "lib") + ":" + str(project.lib_build_dir)
    env_extra = {"LD_LIBRARY_PATH": ld_lib_path}
    cmd = f"timeout 30s {q(bin_path)} --config={q(config_path)}"
    code, out_text, err_text = await run_bash(cmd, env_extra=env_extra, timeout=35)
    return _json_result({
        "binary": bin_path,
        "exit_code": code,
        "stdout": out_text[-4000:],
        "stderr": err_text[-2000:],
        "build_success": build_data.get("success", False),
    })


async def handle_mojo_doc(project: Project, _args: dict) -> dict[str, Any]:
    mb = project.mojo_bin
    if not mb:
        return _unavailable("mojo binary not found")
    src_dir = str(project.src_dir)
    out_dir = str(project.build_dir / "docs")
    code, out_text, err_text = await run_bash(f"{q(mb)} doc {q(src_dir)} --output {q(out_dir)}")
    Path(out_dir).mkdir(parents=True, exist_ok=True)
    return _json_result({
        "success": code == 0,
        "output_dir": out_dir,
        "stdout": out_text[-2000:],
        "stderr": err_text[-1000:],
    })


async def handle_c_lib_build(project: Project, args: dict) -> dict[str, Any]:
    build_type = args.get("build_type", "Release")
    cmake_cmd = f"cmake -B {q(str(project.lib_build_dir))} " \
                f"-DCMAKE_BUILD_TYPE={build_type} " \
                f"-DTUXHUBBLE_SHARED_LIB=ON " \
                f"-DTUXHUBBLE_STATIC_LIB=OFF " \
                f"-DTUXHUBBLE_BUILD_TESTS=OFF " \
                f"{q(str(project.lib_dir))}"
    build_cmd = f"cmake --build {q(str(project.lib_build_dir))} --parallel"
    cp_cmd = f"cp {q(str(project.lib_build_dir))}/libtuxhubble.so*" \
             f" {q(str(project.build_dir / 'lib'))}/ 2>/dev/null || true"
    full_cmd = f"{cmake_cmd} && {build_cmd} && {cp_cmd}"
    code, out_text, err_text = await run_bash(full_cmd)
    lib_out = project.build_dir / "lib" / "libtuxhubble.so"
    copied = lib_out.exists()
    return _json_result({
        "success": code == 0,
        "copied_to_build_lib": copied,
        "build_type": build_type,
        "stdout": out_text[-4000:],
        "stderr": err_text[-2000:],
    })


async def handle_c_lib_clean(_project: Project, _args: dict) -> dict[str, Any]:
    lb = _project.lib_build_dir
    blib = _project.build_dir / "lib"
    removed = 0
    if lb.exists():
        shutil.rmtree(lb, ignore_errors=True)
        removed += 1
    if blib.exists():
        shutil.rmtree(blib, ignore_errors=True)
        removed += 1
    return _ok(f"C lib build dirs cleaned ({removed} directories removed)")


async def handle_make_all(project: Project, _args: dict) -> dict[str, Any]:
    code, out_text, err_text = await run_bash(f"cd {q(str(project.root))} && make all", timeout=600)
    return _json_result({
        "success": code == 0,
        "exit_code": code,
        "stdout": out_text[-5000:],
        "stderr": err_text[-3000:],
    })


async def handle_make_clean(project: Project, _args: dict) -> dict[str, Any]:
    code, out_text, err_text = await run_bash(f"cd {q(str(project.root))} && make clean")
    return _json_result({
        "success": code == 0,
        "exit_code": code,
        "stdout": out_text,
        "stderr": err_text,
    })


async def handle_install(project: Project, _args: dict) -> dict[str, Any]:
    sh = project.install_sh
    if not sh.exists():
        return _unavailable(f"Install script not found: {sh}")
    code, out_text, err_text = await run_bash(f"sudo bash {q(str(sh))}", timeout=300)
    return _json_result({
        "success": code == 0,
        "exit_code": code,
        "stdout": out_text[-5000:],
        "stderr": err_text[-3000:],
    })


# ═══════════════════════════════════════════════════════════════════
# Registro de herramientas MCP
# ═══════════════════════════════════════════════════════════════════

TOOL_REGISTRY: dict[str, dict[str, Any]] = {}


def register_tool(name: str, description: str, handler):
    TOOL_REGISTRY[name] = {
        "description": description,
        "handler": handler,
        "input_schema": {
            "type": "object",
            "properties": {
                "variant": {
                    "type": "string",
                    "description": "Variant de compilación: release (default) o debug",
                },
                "build_type": {
                    "type": "string",
                    "description": "CMake build type: Release (default) o Debug",
                },
                "config_path": {
                    "type": "string",
                    "description": "Ruta al archivo de configuración TOML",
                },
                "extra_flags": {
                    "type": "array",
                    "items": {"type": "string"},
                    "description": "Banderas adicionales para passar al comando Mojo",
                },
            },
            "additionalProperties": False,
        },
    }


def _register_all() -> None:
    register_tool(
        "mojo_version",
        "Muestra la versión del toolchain Mojo instalado.",
        handle_mojo_version,
    )
    register_tool(
        "mojo_build",
        "Compila src/main.mojo con el compilador Mojo (variant=release|debug). "
        "Genera build/bin/tuxhubble.",
        handle_mojo_build,
    )
    register_tool(
        "mojo_fmt",
        "Formatea todos los archivos .mojo en src/ con `mojo format --in-place`.",
        handle_mojo_fmt,
    )
    register_tool(
        "mojo_check",
        "Ejecuta análisis estático (`mojo check`) sobre src/. Identifica warnings y errores.",
        handle_mojo_check,
    )
    register_tool(
        "mojo_test",
        "Ejecuta tests: Mojo (src/test/) y Python (tests/*).",
        handle_mojo_test,
    )
    register_tool(
        "mojo_run",
        "Compila y ejecuta el daemon tuxhubble con el config dado (timeout 30s).",
        handle_mojo_run,
    )
    register_tool(
        "mojo_doc",
        "Genera documentación API en build/docs/ desde fuentes Mojo.",
        handle_mojo_doc,
    )
    register_tool(
        "c_lib_build",
        "Construye libtuxhubble.so con CMake (build_type=Release|Debug). Copia .so a build/lib/.",
        handle_c_lib_build,
    )
    register_tool(
        "c_lib_clean",
        "Elimina directorios de build de C (lib-tuxhubble/ y build/lib/).",
        handle_c_lib_clean,
    )
    register_tool(
        "env_check",
        "Diagnóstico completo del entorno: pixi, Python, Mojo, gcc, FFmpeg, dependencias, plataforma.",
        handle_env_check,
    )
    register_tool(
        "project_info",
        "Estructura del proyecto, fuentes, artefactos construidos, rutas clave.",
        handle_project_info,
    )
    register_tool(
        "device_tree_probe",
        "Lee /proc/device-tree para detectar SOC, vendor, plataforma objetivo.",
        handle_device_tree_probe,
    )
    register_tool(
        "sysinfo_probe",
        "Captura métricas de sistema en tiempo real: load avg, RAM, presión, temperaturas.",
        handle_sysinfo_probe,
    )
    register_tool(
        "ffmpeg_probe",
        "Detecta backend FFmpeg disponible (hwaccels, versión, forks compatibles).",
        handle_ffmpeg_probe,
    )
    register_tool(
        "config_read",
        "Lee y estructura el archivo tuxhubble.toml mostrando todas las secciones.",
        handle_config_read,
    )
    register_tool(
        "hardware_profiles",
        "Extrae los perfiles de hardware (high/medium/low) definidos en tuxhubble.toml.",
        handle_hardware_profiles,
    )
    register_tool(
        "make_all",
        "Ejecuta 'make all' en el workspace: setup → c-build → mojo-build → install.",
        handle_make_all,
    )
    register_tool(
        "make_clean",
        "Ejecuta 'make clean': elimina build/, dist/ y artefactos intermedios.",
        handle_make_clean,
    )
    register_tool(
        "install",
        "Ejecuta scripts/install.sh para instalar tuxhubble en el sistema (requires sudo).",
        handle_install,
    )


# ═══════════════════════════════════════════════════════════════════
# JSON-RPC 2.0 over stdio
# ═══════════════════════════════════════════════════════════════════

class MCPClient:
    """Manejador de requests JSON-RPC 2.0 para un único cliente stdio."""

    def __init__(self, project: Project, reader: asyncio.StreamReader) -> None:
        self.project = project
        self._reader = reader

    # ── Tools ──────────────────────────────────────────────────────
    async def list_tools(self) -> list[dict[str, Any]]:
        tools = []
        for name, meta in TOOL_REGISTRY.items():
            tools.append({
                "name": name,
                "description": meta["description"],
                "inputSchema": meta["input_schema"],
            })
        return tools

    async def call_tool(self, name: str, args: dict) -> dict[str, Any]:
        handler = TOOL_REGISTRY.get(name)
        if not handler:
            return _unavailable(f"Unknown tool: {name}")
        if name in _UNAVAILABLE_TOOLS:
            return _unavailable(f"'{name}' no aplicable en {PROJECT_NAME} (proyecto Mojo+C cámara)")
        try:
            return await handler(self.project, args)
        except Exception as exc:
            return _unavailable(f"Internal error in {name}: {exc!r}")

    # ── Initialize ─────────────────────────────────────────────────
    async def initialize(self, params: dict) -> dict[str, Any]:
        client_id = params.get("clientId", "unknown")
        client_name = params.get("clientInfo", {}).get("name", "unknown")
        _log("info", f"initialize from {client_name} (id={client_id})")
        return {
            "protocolVersion": "2024-11-05",
            "capabilities": {
                "tools": {},
                "resources": {},
            },
            "serverInfo": {
                "name": "tuxhubble-mcp-server",
                "version": VERSION,
            },
            "instructions": (
                f"TuxHubble {VERSION} MCP server.\n"
                f"Workspace: {self.project.root}\n"
                f"Python: {self.project.python_bin}\n"
                f"Mojo: {self.project.mojo_bin or 'not found'}\n\n"
                "Tools disponibles:\n"
                "  • env_check          — Diagnóstico completo del entorno\n"
                "  • project_info       — Estructura y estado del proyecto\n"
                "  • device_tree_probe  — Detección de plataforma hardware\n"
                "  • sysinfo_probe      — Métricas de sistema en tiempo real\n"
                "  • ffmpeg_probe       — Backend FFmpeg detectado\n"
                "  • config_read        — Config tuxhubble.toml estructurada\n"
                "  • hardware_profiles  — Perfiles de hardware disponibles\n\n"
                "Build (Mojo):\n"
                "  • mojo_version       — Versión toolchain\n"
                "  • mojo_build         — Compilar main.mojo → build/bin/tuxhubble\n"
                "  • mojo_fmt           — Formatear fuentes Mojo\n"
                "  • mojo_check         — Análisis estático / lint\n"
                "  • mojo_test          — Tests unitarios (Mojo + Python)\n"
                "  • mojo_run           — Compilar y ejecutar el daemon\n"
                "  • mojo_doc           — Generar docs API\n\n"
                "Build (C lib):\n"
                "  • c_lib_build        — Construir libtuxhubble.so\n"
                "  • c_lib_clean        — Limpiar builds de C\n\n"
                "Orquestación:\n"
                "  • make_all           — make all (todo: setup + C + Mojo + install)\n"
                "  • make_clean         — make clean\n"
                "  • install            — scripts/install.sh (requiere sudo)"
            ),
        }

    # ── Request loop ───────────────────────────────────────────────
    async def _read_message(self) -> Optional[bytes]:
        """Lee una línea completa del stdin."""
        line = await self._reader.readline()
        if not line or line in (b"\n", b"\r\n"):
            return None
        return line.rstrip(b"\r\n")

    async def serve_once(self) -> bool:
        """Procesa un solo request y responde. Retorna False si hay cierre."""
        raw = await self._read_message()
        if raw is None:
            return False
        try:
            req = json.loads(raw.decode("utf-8"))
        except json.JSONDecodeError as exc:
            resp = {"jsonrpc": "2.0", "error": {
                "code": -32700, "message": f"Parse error: {exc}"
            }, "id": None}
            await self._write(resp)
            return True

        method = req.get("method", "")
        params = req.get("params", {})
        req_id = req.get("id")

        try:
            if method == "initialize":
                result = await self.initialize(params)
            elif method == "initialized":
                result = {"status": "ok"}
            elif method == "tools/list":
                result = {"tools": await self.list_tools()}
            elif method == "tools/call":
                tool_name = params.get("name", "")
                tool_args = params.get("arguments", {})
                result = await self.call_tool(tool_name, tool_args)
            elif method == "ping":
                result = {"status": "pong"}
            else:
                result = {"error": {"code": -32601, "message": f"Method not found: {method}"}}
        except Exception as exc:
            _log("error", f"Unhandled exception: {exc!r}")
            result = {"error": {"code": -32603, "message": str(exc)}}

        resp = {"jsonrpc": "2.0", "result": result, "id": req_id}
        await self._write(resp)
        return True

    async def _write(self, obj: dict) -> None:
        payload = (json.dumps(obj, ensure_ascii=False) + "\n").encode("utf-8")
        sys.stdout.buffer.write(payload)
        sys.stdout.buffer.flush()


async def main_async(argv: list[str]) -> int:
    global _LOG_LEVEL

    parser = argparse.ArgumentParser(description=f"MCP Server for {PROJECT_NAME} {VERSION}")
    parser.add_argument("--workspace", required=True, help="Root del workspace tuxhubble")
    parser.add_argument("--timeout", type=int, default=_DEFAULT_TIMEOUT,
                        help=f"Timeout por comando en segundos (default {_DEFAULT_TIMEOUT})")
    parser.add_argument("--backend", choices=["native", "auto"], default="auto",
                        help="Backend de ejecución (default: auto)")
    parser.add_argument("--log-level", choices=["debug", "info", "warn", "error"],
                        default=_LOG_LEVEL, help="Nivel de log (default: info)")
    args = parser.parse_args(argv)

    # Propagar el log-level a la función _log
    _LOG_LEVEL = args.log_level

    _log("info", f"Starting {PROJECT_NAME} MCP server (workspace={args.workspace})")

    project = Project(args.workspace)
    if project.root.name != "tuxhubble":
        _log("warn", f"Workspace basename is '{project.root.name}', expected 'tuxhubble'")

    _log("info", f"Python:   {project.python_bin}")
    _log("info", f"Mojo:     {project.mojo_bin or 'NOT FOUND'}")
    _log("info", f"C lib:    {project.lib_path or 'NOT BUILT'}")
    _log("info", f"Binary:   {project.binary_path} {'✓' if project.has_binary else '✗'}")
    _log("info", f"Config:   {project.config_file} {'✓' if project.config_file.exists() else '✗'}")
    _log("info", f"Tools:    {len(TOOL_REGISTRY)} registered")

    # ── Conectar stdin como StreamReader (patrón asyncio estándar) ──
    loop = asyncio.get_running_loop()
    reader = asyncio.StreamReader()
    protocol = asyncio.StreamReaderProtocol(reader)
    await loop.connect_read_pipe(lambda: protocol, sys.stdin)
    _log("info", "stdio transport ready")

    client = MCPClient(project, reader)

    keep_going = True
    while keep_going:
        try:
            keep_going = await client.serve_once()
        except asyncio.CancelledError:
            break
        except Exception as exc:
            _log("error", f"Request loop error: {exc!r}")
            break

    _log("info", "MCP server shutting down")
    return 0


def main() -> None:
    try:
        exit_code = asyncio.run(main_async(sys.argv[1:]))
        sys.exit(exit_code)
    except KeyboardInterrupt:
        sys.exit(0)
    except Exception as exc:
        print(json.dumps({
            "jsonrpc": "2.0",
            "error": {"code": -32603, "message": str(exc)},
            "id": None,
        }), file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    _register_all()
    main()