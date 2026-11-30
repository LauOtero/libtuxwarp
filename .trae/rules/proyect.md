# Reglas del Proyecto: Ingeniería de Sistemas en Tiempo Real

## Idioma y Comunicación
- **Idioma Obligatorio**: Responde SIEMPRE en español en todas tus explicaciones, análisis de código, diagnósticos, advertencias y comentarios dentro del código fuente.

## Activación Obligatoria de la Skill
- Siempre que vayas a crear, editar, depurar o revisar cualquier archivo `.c` o `.h`, o cuando se discuta arquitectura en C, diseño de memoria, concurrencia o rendimiento, DEBES cargar de inmediato y aplicar estrictamente la skill `c-deterministic-realtime` ubicada en `.trae/skills/c-realtime-engine/SKILL.md`.
- No generes ni una sola línea de código en C sin haber aplicado antes las directrices definidas en `c-deterministic-realtime`.

## Restricciones Innegociables
- Nunca introduzcas asignación dinámica de memoria (`malloc`, `free`, etc.) en rutas de ejecución (*runtime*).
- Nunca dejes advertencias del compilador sin resolver; todo el código en C generado debe compilar limpio bajo `-Wall -Wextra -Werror -Wpedantic`.
- Indica siempre de forma explícita si un cambio propuesto afecta al determinismo, a la alineación de caché o al tiempo de ejecución en el peor caso (*WCET*).
- **Generación y actualización de SDK**: Cuando el proyecto compila una nueva librería (`libtuxwarp.so`), el SDK debe regenerarse automáticamente siguiendo la estructura estándar. El SDK es la interfaz C-ÁBI estable para consumidores externos (Mojo FFI, Python wrappers, plugins KPLUG, aplicaciones Node.js/TypeScript). Estructura SDK obligatoria:
  - `sdk/lib/` - Bibliotecas compartidas compiladas (.so, .so.0, .so.0.x)
  - `sdk/include/libtuxwarp/` - Headers públicos de la API C
  - `sdk/share/cmake/` - Módulos CMake find-package (libtuxwarp.cmake)
  - `sdk/package.json` - Manifiesto npm para integración TypeScript/JavaScript
  - `sdk/README.md` - Documentación básica de instalación, métodos públicos y ejemplos mínimos
  - **Excluir obligatoriamente** de la SDK: archivos de desarrollo, tests, fuentes sin compilar, documentación extendida que no sea estrictamente necesaria para la integración

## Estructura de directorios estandarizada para archivos generados

### Propósito
Formalizar la organización del proyecto para que todo nuevo código (`.c`, `.h`) siga rutas predecibles sin reubicación manual. El proyecto ya cumple >95% de estas convenciones (ej: `include/db/sqlite.h` + `src/db/sqlite.c`).

### Ubicaciones obligatorias
- **`.h` headers**: obligatoriamente bajo `include/` o subcarpetas por categoría
- **`.c` implementations**: obligatoriamente bajo `src/` o subcarpetas por categoría

### Subcarpetas `include/` (archivos de interfaz)
- `include/protocol/` - Drivers de hardware, EtherCAT/Ethertux
- `include/sdk/` - SDK C-ÁBI estable (`tuxwarp_sdk.h`, tipos opacos) - **Exención**: La SDK generada en `sdk/include/libtuxwarp/` tiene estructura propia para distribución externa
- `include/resilience/` - Watchdogs, recuperación, kares, WAL
- `include/hardware/` - Controladores hardware, kerneles, hwaccel
- `include/api/` - Definiciones API principales (abi.h, rt.h, etc.)
- `include/concurrency/` - Bufferes concurrency (mpmc, ring, bounded, obs)
- `include/memory/` - Gestión de memoria (mem.h)
- `include/simd/` - Optimizaciones SIMD (simd.h)
- `include/utils/` - Utilidades varias
- `include/api/` - Headers de bajo nivel y tipos opacos
- *(existentes adicionales: `include/integrity/`, `include/ipc/`, `include/compression/`, `include/accel/`)*

### Subcarpetas `src/` (implementaciones)
- `src/protocol/` - Drivers EtherCAT/Ethertux, protocolo
- `src/transport/` - Capas transporte, phsync, Can, UART, SPI, I2C, USB, WebSocket
- `src/resilience/` - Job queue, kares, WAL, recuperación
- `src/hwaccel/` - Aceleración hardware, CRC-32C, GF(2^8)
- `src/core/` - Núcleo central, framework TuxRT
- `src/simd/` - Implementaciones SIMD (AVX-512/AVX2/NEON/SVE)
- `src/utils/` - Utilidades varias, configuración
- `src/integration/` - Integración con sistemas externos
- `src/benchmark/` - Pruebas de rendimiento y benchmarking
- `src/hardware/` - Controladores hardware específicos
- *(existentes adicionales: `src/core/`, `src/compression/*)*

### Subcarpetas `sdk/` (SDK distribuible - exención a la regla de ubicación)
Esta carpeta es una excepción a la regla de ubicación de nuevos archivos, ya que contiene la distribución lista para consumo externo. Su estructura está fija y no debe contener:
- ❌ Archivos de desarrollo (.c sin compilar, archivos .o)
- ❌ Archivos de test o validación
- ❌ Fuentes sin compilar
- ❌ Documentación extendida innecesaria
- ✅ Solo debe contener: binarios compilados, headers públicos, cmake, package.json, README.md

### Validaciones automáticas (CI check)
1. Todo `.nuevo` archivo `.c` → debe estar bajo `src/` o sus subcarpetas (exentos: `test/`, `build/`, `build_debug/`, `sdk/`). Si no encaja en ninguna subcarpeta existente, crear una nueva subcarpeta con nombre descriptivo bajo `src/`.
2. Todo `.nuevo` archivo `.h` → debe estar bajo `include/` o sus subcarpetas (exentos: `test/`, `build/`, `build_debug/`, `sdk/`). Si no encaja en ninguna subcarpeta existente, crear una nueva subcarpeta con nombre descriptivo bajo `include/`.
3. Archivos fuera de estas rutas → marcados por CI como warning/error (no aplica a `test/`, `build/`, `build_debug/`, `sdk/`)
4. `#include` directives → deben usar rutas relativas consistentes (`"db/sqlite.h"` no rutas absolutas)

### Nota sobre creación de nuevas subcarpetas
Si un nuevo archivo `.c` o `.h` no encaja en las subcarpetas definidas (por categoría o tipo de código), se debe crear una nueva subcarpeta con un nombre descriptivo que siga la convención de nomenclatura del proyecto. El nombre debe reflejar la funcionalidad o propósito del archivo (p. ej., `src/gpio/` para archivos de control GPIO, `include/network/` para headers de red). La creación de nuevas subcarpetas debe documentarse en el historial del proyecto y comunicarse al equipo de mantenimiento.

### Nota sobre directorios de build y test
Los directorios `test/`, `build/`, y `build_debug/` contienen archivos generados o de validación que están exentos de la regla de ubicación de nuevos archivos. Estos son artefactos esperados del ciclo de desarrollo y no deben reubicarse según esta regla. La regla se aplica exclusivamente a nuevo código añadido al repositorio. **La carpeta `sdk/` es una excepción diseñada para distribución externa.**

### Nota
Esta regla es una formalización documentada de la organización existente. No requiere cambios estructurales inmediatos, pero sirve como guía para nuevos archivos y revisiones de código. El proyecto mantiene coherencia natural en su estructura. El par `include/db/sqlite.h` + `src/db/sqlite.c` sirve como modelo de consistencia para nuevos módulos de base de datos.

### Regla Adicional: Generación Automática de SDK (Post-compilación)
Después de cualquier compilación exitosa de `libtuxwarp.so`:
1. Ejecutar `cmake --install . --prefix <ruta_sdk>` o script equivalente
2. Copiar binarios desde `build/lib/` a `sdk/lib/`
3. Copiar headers desde `include/libtuxwarp/` a `sdk/include/libtuxwarp/`
4. Actualizar `sdk/share/cmake/` con nuevos módulos CMake si es necesario
5. Actualizar `sdk/package.json` con versión y puntos de entrada actualizados
6. Generar/actualizar `sdk/README.md` con información de la versión actual
7. Verificar que `sdk/` no contenga archivos innecesarios (validación CI incluida)