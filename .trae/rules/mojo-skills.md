---
description: Mapeo de skills de Mojo a casos de uso — cargar la skill correspondiente antes de cada tarea
globs: ["**/*.mojo", "**/*.c", "**/*.h"]
---

# Reglas de Invocación de Skills de Mojo

Este archivo define **cuándo invocar cada skill** disponible en `.trae/skills/` para tareas Mojo/C11 en TuxedoRT-Mojo. Cada skill se invoca con `Skill(name="skill-name")` al inicio de la tarea correspondiente.

---

## Tabla de Decisión Rápida

| Situación / Tarea | Skill a Invocar | Prioridad |
|-------------------|-----------------|-----------|
| **Escribir/revisar código Mojo** (sintaxis, traits, tipos, pattern matching) | `mojo-syntax` | 🔴 Obligatorio siempre |
| **Diseñar API pública** (structs, traits, @fieldwise_init, @implicit, @export) | `mojo-api-design` | 🔴 Antes de definir API pública |
| **Interoperar con C/FFI** (external_call, CStringSpan, OwnedDLHandle, libs C) | `mojo-c-ffi` | 🔴 Antes de FFI C↔Mojo |
| **Interoperar con Python** (PythonInterface, PythonObject, módulos extensión) | `mojo-python-interop` | 🔴 Antes de código Mojo↔Python |
| **Paralelismo CPU** (parallelize, sync_parallelize, parallelize_over_rows) | `mojo-parallelize` | 🟡 Antes de loops paralelos |
| **Concurrencia segura** (Atomic, Ordering, BlockingSpinLock, anti-patrones) | `mojo-concurrency-patterns` | 🟡 Antes de código concurrente |
| **Metaprogramación** (comptime, parameterización, @fieldwise_init, reflexión) | `mojo-metaprogramming` | 🟡 Antes de código generativo compile-time |
| **GPU / kernels** (NVIDIA, AMD, Apple Silicon, device code) | `mojo-gpu-fundamentals` | 🟡 Antes de kernels GPU |
| **Tests unitarios** (TestSuite, assert_*, tests parametrizados) | `mojo-testing` | 🟢 Antes de escribir tests |
| **Profiling CPU** (max.profiler, --time-profile, perf, VTune) | `mojo-cpu-profiling` | 🟢 Antes de optimizar cuellos de botella |
| **Serialización** (EmberJSON, Python JSON/YAML, Writable/Writer) | `mojo-serialization` | 🟢 Antes de serializar/deserializar |
| **Networking** (flare, lightbug_http, Python requests/aiohttp) | `mojo-networking` | 🟢 Antes de código de red |
| **Empaquetado/distribución** (conda, rattler-build, mojo precompile) | `mojo-packaging` | 🟢 Antes de release/publish |
| **Nuevo proyecto Mojo/MAX** (pixi/uv, estructura, config) | `mojo-mix-new-project` | 🟢 Al iniciar proyecto nuevo |
| **Debug flow** (mojo_build/test/run fallan, stack traces, LLDB) | `mojo-debug-flow` | 🔴 **Solo cuando falla build/test/run** |
| **Revisión idiomática** (antes de dar cambio por finalizado) | `mojo-idiomatic-review` | 🔴 **Obligatorio al terminar cambios .mojo** |
| **AsyncRT internals** (diagnóstico ThreadPoolWorkQueue, AsyncValue) | `mojo-asyncrt-internals` | ⚪ Solo diagnóstico bajo nivel |
| **AsyncRT público** (WorkQueue, AsyncValue, CPUDevice) | `mojo-async-rt` | ⚪ Solo código bajo nivel / MAX internals |

---

## Reglas de Invocación Obligatoria

### 1. `mojo-syntax` — **SIEMPRE PRIMERO**
```python
# ANTES de escribir/editar CUALQUIER archivo .mojo
Skill(name="mojo-syntax")
```
- Corrige sintaxis obsoleta (`fn`, `alias`, `@parameter`, `let` → `def`, `var`, `comptime`)
- Cubre traits, tipos, punteros, orígenes, pattern matching, enums, errores, closures
- Índice completo stdlib y paquetes terceros

### 2. `mojo-idiomatic-review` — **SIEMPRE AL FINAL**
```python
# ANTES de marcar tarea como completada en archivos .mojo
Skill(name="mojo-idiomatic-review")
```
- Revisa contra `idiomatic-mojo.md`
- Aplica junto con `mojo-syntax`
- Cubre match/case, StringSpan inmutable, comptime, closures unificados

---

## Reglas por Categoría de Tarea

### 🔧 API Pública y Diseño de Librerías
```python
# Diseñar structs públicos, traits, convenciones argumentos (imm/mut/var/deinit/out/ref)
Skill(name="mojo-api-design")
# Usa junto con: mojo-syntax, mojo-idiomatic-review
```

### 🔗 FFI y C Interop
```python
# Llamar librerías C, external_call, CStringSpan, OwnedDLHandle, tipos C
Skill(name="mojo-c-ffi")
# Usa junto con: mojo-syntax
```

### 🐍 Python Interop
```python
# Módulos extensión Python, envolver structs Mojo, convertir tipos
Skill(name="mojo-python-interop")
# Usa junto con: mojo-syntax, mojo-c-ffi (si hay C de por medio)
```

### ⚡ Paralelismo y Concurrencia
```python
# parallelize(), sync_parallelize(), parallelize_over_rows()
Skill(name="mojo-parallelize")

# Atomic, Ordering, BlockingSpinLock, BlockingScopedLock, data partitioning
Skill(name="mojo-concurrency-patterns")
# NO usar async público (eliminado v1.1.0), NO __async/__await (inestables v1.2.0)
```

### 🧠 Metaprogramación Compile-Time
```python
# comptime, parameterización structs/funciones, comptime for/if, @fieldwise_init, @implicit, type_of
Skill(name="mojo-metaprogramming")
```

### 🎮 GPU / Aceleradores
```python
# Kernels GPU, device code, NVIDIA/AMD/Apple Silicon
Skill(name="mojo-gpu-fundamentals")
# Usa junto con: mojo-syntax
```

### ✅ Testing
```python
# TestSuite, assert_equal, assert_true, assert_almost_equal, assert_raises, parametrized
Skill(name="mojo-testing")
# No usar subcomando `mojo test` eliminado
```

### 📊 Profiling y Optimización
```python
# max.profiler.cpu, max.profiler.profiling_range, --time-profile, perf, VTune
Skill(name="mojo-cpu-profiling")
# Invocar ANTES de optimizar para localizar cuellos de botella
```

### 📦 Serialización
```python
# EmberJSON (JSON con reflexión), Python JSON/YAML, Writable/Writer, Span[Byte]
Skill(name="mojo-serialization")
# No hay std.json oficial en Mojo 1.2.0
```

### 🌐 Networking
```python
# flare (HTTP/1.1, HTTP/2, HTTP/3, WebSocket, TLS, TCP, UDP), lightbug_http, Python interop
Skill(name="mojo-networking")
# No hay cliente HTTP público en std.net
```

### 📦 Packaging y Distribución
```python
# conda packages, rattler-build, mojo precompile, recipe.yaml, modular-community
Skill(name="mojo-packaging")
# No usar `mojo package` para distribución entre versiones compilador
```

### 🆕 Nuevo Proyecto
```python
# pixi/uv init, estructura proyecto, configuración Mojo/MAX
Skill(name="mojo-mix-new-project")
```

---

## Reglas de Diagnóstico (Solo Cuando Fallan Cosas)

### 🐛 `mojo-debug-flow` — **SOLO CUANDO FALLA BUILD/TEST/RUN**
```python
# mojo_build, mojo_test o mojo_run fallan
# Stack traces con símbolos mangleados
# Preparar sesión LLDB
Skill(name="mojo-debug-flow")
# Aplica junto con: mojo-syntax
```

### 🔬 `mojo-asyncrt-internals` — **SOLO DIAGNÓSTICO ARQUITECTÓNICO**
```python
# Entender ThreadPoolWorkQueue, AsyncValue, CPUDevice, relación con parallelize()
# NO es API pública de programación asíncrona
Skill(name="mojo-asyncrt-internals")
```

### ⚙️ `mojo-async-rt` — **SOLO CÓDIGO BAJO NIVEL / MAX INTERNALS**
```python
# WorkQueue, AsyncValue, CPUDevice, estado inestabilidad API async
# API público async eliminado en v1.1.0, __async/__await inestables v1.2.0
Skill(name="mojo-async-rt")
```

---

## Flujo de Trabajo Recomendado

### Para NUEVA FUNCIONALIDAD Mojo:
```
1. Skill(mojo-syntax)              ← SIEMPRE primero
2. Skill(mojo-api-design)          ← Si API pública
3. Skill(mojo-c-ffi)               ← Si FFI C
4. Skill(mojo-python-interop)      ← Si Python
5. Skill(mojo-parallelize)         ← Si paralelismo CPU
6. Skill(mojo-concurrency-patterns)← Si concurrencia
7. Skill(mojo-metaprogramming)     ← Si metaprogramación
8. Skill(mojo-gpu-fundamentals)    ← Si GPU
9. Skill(mojo-testing)             ← Escribir tests
10. mojo_fmt + mojo_build + mojo_test  ← Vía MCP tuxedort-mojo
11. Skill(mojo-idiomatic-review)   ← SIEMPRE al final
```

### Para DEBUG/FIX:
```
1. Skill(mojo-debug-flow)          ← Si build/test/run falla
2. Skill(mojo-syntax)              ← Re-verificar sintaxis
3. mojo_build / mojo_test          ← Vía MCP
4. Skill(mojo-idiomatic-review)    ← Antes de finalizar
```

### Para OPTIMIZACIÓN:
```
1. Skill(mojo-cpu-profiling)       ← LOCALIZAR cuello de botella ANTES
2. Skill(mojo-parallelize)         ← Si paralelizable
3. Skill(mojo-concurrency-patterns)← Si concurrencia
4. Skill(mojo-gpu-fundamentals)    ← Si GPU
5. mojo_build + mojo_test + mojo_bench  ← Vía MCP
6. Skill(mojo-idiomatic-review)
```

### Para RELEASE/PUBLISH:
```
1. Skill(mojo-packaging)           ← conda, rattler-build, precompile
2. mojo_doc                        ← Vía MCP (regenerar docs API)
3. Skill(mojo-idiomatic-review)
```

---

## Prohibiciones

- ❌ **NO** invocar `mojo-debug-flow`, `mojo-asyncrt-internals`, `mojo-async-rt` como rutina — solo para diagnóstico específico
- ❌ **NO** saltarse `mojo-syntax` al escribir código Mojo
- ❌ **NO** saltarse `mojo-idiomatic-review` al finalizar cambios `.mojo`
- ❌ **NO** usar `async`/`await` público (eliminado v1.1.0) ni `__async`/`__await` (inestables v1.2.0) — usar `parallelize()` en su lugar
- ❌ **NO** inventar comandos MCP — usar exclusivamente `tuxedort-mojo` tools listadas en `mojo.md`

---

## Referencias Rápidas de Skills

| Skill | Archivo SKILL.md | Referencias Adicionales |
|-------|------------------|------------------------|
| mojo-syntax | `.trae/skills/mojo-syntax/SKILL.md` | `references/idiomatic-mojo.md`, `references/releases.md`, `references/stdlib.md` |
| mojo-api-design | `.trae/skills/mojo-api-design/SKILL.md` | — |
| mojo-c-ffi | `.trae/skills/mojo-c-ffi/SKILL.md` | — |
| mojo-python-interop | `.trae/skills/mojo-python-interop/SKILL.md` | — |
| mojo-parallelize | `.trae/skills/mojo-parallelize/SKILL.md` | — |
| mojo-concurrency-patterns | `.trae/skills/mojo-concurrency-patterns/SKILL.md` | — |
| mojo-metaprogramming | `.trae/skills/mojo-metaprogramming/SKILL.md` | — |
| mojo-gpu-fundamentals | `.trae/skills/mojo-gpu-fundamentals/SKILL.md` | — |
| mojo-testing | `.trae/skills/mojo-testing/SKILL.md` | — |
| mojo-cpu-profiling | `.trae/skills/mojo-cpu-profiling/SKILL.md` | — |
| mojo-serialization | `.trae/skills/mojo-serialization/SKILL.md` | — |
| mojo-networking | `.trae/skills/mojo-networking/SKILL.md` | — |
| mojo-packaging | `.trae/skills/mojo-packaging/SKILL.md` | — |
| mojo-mix-new-project | `.trae/skills/mojo-mix-new-project/SKILL.md` | — |
| mojo-debug-flow | `.trae/skills/mojo-debug-flow/SKILL.md` | — |
| mojo-idiomatic-review | `.trae/skills/mojo-idiomatic-review/SKILL.md` | `references/idiomatic-mojo.md` |
| mojo-async-rt | `.trae/skills/mojo-async-rt/SKILL.md` | — |
| mojo-asyncrt-internals | `.trae/skills/mojo-asyncrt-internals/SKILL.md` | — |

---

## Integración con `mojo.md` (MCP tuxedort-mojo)

Esta regla **complementa** a `mojo.md`:
- `mojo.md` = **herramientas MCP de build/test/run** (ejecutar comandos)
- `mojo-skills.md` = **knowledge skills** (saber QUÉ y CÓMO hacer antes de ejecutar)

**Ambas se aplican simultáneamente** en archivos `.mojo`, `.c`, `.h`.