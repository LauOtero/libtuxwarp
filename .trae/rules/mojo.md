---
alwaysApply: true
globs: 
---
# Reglas para TuxedoRT-Mojo

## 1. Estándares de Código Mojo (Nivel Industrial)
Al crear/editar archivos `.mojo`:
- Optimiza para rendimiento ultra bajo latencia, determinismo temporal y cero allocaciones dinámicas en rutas críticas de tiempo real
- Aplica resiliencia absoluta: validación estricta de parámetros de entrada, manejo explícito de todos los casos de error, y logging estructurado sin pérdidas
- Cumplir con las guías de estilo Mojo oficial de TuxedoRT: nombres snake_case para funciones, PascalCase para structs, MAYÚSCULAS para constantes
- Todo código fuente debe incluir comentarios que expliquen propósito, parámetros, valores de retorno y side effects, incluyendo referencias a requisitos funcionales
- Implementar unit tests obligatorios para cada nueva funcionalidad usando el framework de testing Mojo, cubriendo casos límite y escenarios de error

## 2. Compilación y Validación de Mojo (vía MCP)
**Antes de finalizar cualquier modificación en archivos `.mojo`, invoca las herramientas MCP:**

```python
# Verificar toolchain
run_mcp(server_name="tuxedort-mojo", tool_name="mojo_version", args={})

# Formatear código (obligatorio antes de compilar)
run_mcp(server_name="tuxedort-mojo", tool_name="mojo_fmt", args={})

# Compilar en modo release con validaciones estáticas
run_mcp(server_name="tuxedort-mojo", tool_name="mojo_build", args={})

# Ejecutar suite de tests
run_mcp(server_name="tuxedort-mojo", tool_name="mojo_test", args={})
```

- Si `mojo_build` devuelve `exit != 0`: **no continuar**. Reportar exit code, salida completa del compilador y pasos para reproducir.
- Si `mojo_test` falla: **no ejecutar `mojo_run`**; corregir tests primero.

## 3. Desarrollo de la Capa C11 Interoperable (Nexus)
Cualquier modificación en archivos `.c`/`.h` de la capa C11:

```python
# Reconstruir libtuxrt_core.so
run_mcp(server_name="tuxedort-mojo", tool_name="tuxrt_core_shared", args={})

# Verificar que la .so existe y está accesible
run_mcp(server_name="tuxedort-mojo", tool_name="project_info", args={})
```

- Cumplir con el estándar C11 estricto, sin extensiones específicas de compilador
- Asegurar compatibilidad ABI con Mojo: tipos alineados, padding explícito, gestión manual de referencias cruzadas
- Ejecutar tests unitarios de la capa C vía `make test` en el directorio correspondiente antes de integrar con Mojo

## 4. Verificación Pre-Ejecución
Antes de ejecutar cualquier binario del proyecto:

```python
# Confirmar estado de librerías compartidas y rutas del proyecto
run_mcp(server_name="tuxedort-mojo", tool_name="project_info", args={})

# Compilar y ejecutar con LD_LIBRARY_PATH correcto
run_mcp(server_name="tuxedort-mojo", tool_name="mojo_run", args={})
```

- `project_info` valida presencia de `libtuxrt_core.so` en `build/`
- `mojo_run` compila automáticamente y ejecuta con `LD_LIBRARY_PATH` configurado
- Para debugging: usa `mojo_debug` para generar script LLDB, luego ejecuta manualmente `lldb -s <script> -- <binario>`

## 5. Gestión de Versiones y Compatibilidad
```python
# Consultar versión del toolchain Mojo
run_mcp(server_name="tuxedort-mojo", tool_name="mojo_version", args={})

# Diagnóstico completo del entorno (WSL, uv, venv, Mojo, gcc, libs)
run_mcp(server_name="tuxedort-mojo", tool_name="env_check", args={})
```

- Consultar `mojo_version` y `env_check` al introducir nuevas dependencias o modificar configuración de build
- Mantener registro de versiones en `project_manifest.json` solo tras validar compilación completa
- Prohibido usar características experimentales de Mojo o C en producción sin aprobación explícita en manifiesto

## 6. Resiliencia y Post-Ejecución
- Después de ejecutar, revisar latencia, memoria y tiempos de rutas críticas en la salida de `mojo_run` / `mojo_test`
- Si se detectan fugas de memoria o violaciones de acceso: reportar stack trace completo (usa `mojo_demangle` para símbolos mangleados) y pasos de reproducción
- Actualizar documentación en `docs/` con cualquier cambio en API, arquitectura o procedimientos de build
- Para regenerar docs API: `run_mcp(server_name="tuxedort-mojo", tool_name="mojo_doc", args={})`

## 7. Herramientas MCP Disponibles (Referencia Rápida)

| Herramienta MCP | Propósito | Cuándo usar |
|-----------------|-----------|-------------|
| `env_check` | Diagnóstico completo entorno | Inicio de sesión, fallos extraños |
| `mojo_version` | Versión toolchain Mojo | Dudas de compatibilidad |
| `mojo_build` | Compilar `src/main.mojo` | Tras cambios en `.mojo` |
| `mojo_fmt` | Formatear `src/` | Antes de `mojo_build` |
| `mojo_test` | Ejecutar tests | Tras `mojo_build` exitoso |
| `mojo_run` | Compilar + ejecutar binario | Verificación funcional |
| `mojo_doc` | Generar `docs/api.json` | API pública cambió |
| `mojo_precompile` | Precompilar dependencias | Acelerar builds posteriores |
| `mojo_demangle` | Desmanglar símbolo | Leer stack traces |
| `mojo_debug` | Generar script LLDB | Depuración post-mortem |
| `tuxrt_core_shared` | Build `libtuxrt_core.so` | Cambios en C11 |
| `project_info` | Rutas y estado `.so` | Pre-ejecución, diagnóstico |

## 8. Prohibiciones
- No ejecutar `mojo_run` sin `mojo_build` exitoso previo
- No ejecutar `mojo_run` si `mojo_test` falla
- No modificar `MOJO_BIN`, `BUILD_OUT`, `TESTS_DIR`, `DOCS_OUT` sin aprobación
- No saltarse `mojo-syntax` al escribir código Mojo
- **No inventar comandos CLI inexistentes** — usar exclusivamente las herramientas MCP listadas arriba