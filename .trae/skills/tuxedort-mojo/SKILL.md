---
name: tuxedort-mojo
description: Flujo de compilación, test, formato, documentación y ejecución del proyecto TuxedoRT-Mojo usando el MCP tuxedort-mojo. Úsalo al compilar, construir, testear, formatear o ejecutar la capa Mojo (src/main.mojo), el núcleo C11 (libtuxrt_core.so), o al diagnosticar errores de linkage. Aplica junto con mojo-syntax.
---

# Flujo TuxedoRT-Mojo

## Cuándo usar este skill
- Compilar, construir, testear o ejecutar la capa Mojo.
- Formatear o generar documentación API del código Mojo.
- Reconstruir el núcleo C11 (Nexus) o su librería compartida.
- Depurar errores de linkage entre Mojo y Nexus.

**Carga siempre `mojo-syntax` en paralelo** al escribir o modificar archivos `.mojo`.

## Cómo invocar las herramientas MCP
Todas las operaciones se realizan vía `run_mcp` con `server_name="tuxedort-mojo"`:

```python
run_mcp(
    server_name="tuxedort-mojo",
    tool_name="<nombre_herramienta>",
    args={}  # o parámetros específicos (ej. {"symbol": "..."} para mojo_demangle)
)
```

## Secuencia estándar de compilación y ejecución
1. `mojo_version` — verificar toolchain (solo si hay dudas).
2. `tuxrt_core_shared` — reconstruir `libtuxrt_core.so` si cambió el C11.
3. `mojo_build` — compilar la capa Mojo.
4. `project_info` — confirmar presencia del `.so`.
5. `mojo_run` — ejecutar el binario con `LD_LIBRARY_PATH`.

## Secuencia de calidad
1. `mojo_fmt` — formatear `src/` antes de compilar.
2. `mojo_build` — verificar que compila.
3. `mojo_test` — ejecutar la suite de tests.
4. `mojo_doc` — regenerar `docs/api.json` si cambió la API pública.

## Manejo de errores
- `exit=124` → timeout: reducir alcance del cambio y reintentar.
- `exit=127` → toolchain no encontrado: revisar `MOJO_BIN` via `env_check`.
- Error de linkage → repetir `tuxrt_core_shared` antes de `mojo_run`.
- Fallo de tests en `mojo_test` → no ejecutar `mojo_run`; corregir primero.

## Fallback si el MCP no está disponible
1. Verificar `.trae/mcp.json` contiene la entrada `tuxedort-mojo`.
2. Comprobar que `.trae/mcp/mojo_server.py` existe.
3. Ejecutar manualmente `python .trae/mcp/mojo_server.py --workspace .`.
4. **No improvisar comandos equivalentes**: informar al usuario y detenerse.

## Prohibiciones
- No ejecutar `mojo_run` sin `mojo_build` exitoso.
- No ejecutar `mojo_run` si `mojo_test` falla.
- No modificar `MOJO_BIN`, `BUILD_OUT`, `TESTS_DIR` ni `DOCS_OUT` sin aprobación.
- No saltarse `mojo-syntax` al escribir código Mojo.
- **No usar comandos CLI directos** (`mojo build`, `make`, etc.) — siempre vía `run_mcp`.