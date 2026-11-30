---
alwaysApply: true
---
# Regla LSP Mojo
1. Si el LSP de Mojo está activo en el workspace, consultar sus diagnósticos antes de marcar un cambio como terminado.
2. Corregir cualquier error de tipo, origen o convención de argumentos reportado por el LSP antes de compilar.
3. Si el LSP no está disponible, ejecutar el flujo estándar de `mojo_build`.
