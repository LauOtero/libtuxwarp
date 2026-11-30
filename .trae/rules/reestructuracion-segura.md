---
alwaysApply: false
description: Protocolo obligatorio para reestructuración segura de carpetas
---
# Protocolo obligatorio: reestructuración segura de carpetas

**Objetivo:** crear carpetas, mover archivos de programación y eliminar carpetas antiguas sin pérdida, corrupción ni rutas rotas, con trazabilidad completa y reversión automática.

**Limitación:** TraeCode no tiene acceso a carpetas externas. El backup se realiza dentro del proyecto, en `.trae/backups/`, y queda excluido del índice de TraeCode.

## Reglas críticas

1. Sin backup verificado no se modifica nada.
2. Toda acción debe quedar registrada en el log de auditoría.
3. Procesar archivo por archivo; prohibido mover o eliminar en lote.
4. Ante error, conflicto o fallo de hash: abortar, restaurar desde el backup interno y notificar.
5. No eliminar originales hasta la verificación global y la aprobación explícita del usuario.

## Fase 1 — Backup interno y auditoría previa

- Crear backup completo del subárbol afectado (o del proyecto completo excluyendo `.trae/backups/`) en `.trae/backups/YYYYMMDD-HHMMSS/`.
- Verificar integridad SHA-256 de todos los archivos del backup contra los originales; guardar hashes en `.trae/backups/YYYYMMDD-HHMMSS/hashes.log`.
- Registrar en `.trae/backups/YYYYMMDD-HHMMSS/auditoria.log` la lista completa de archivos de programación: rutas originales, tamaños, fechas de última modificación y hashes SHA-256.
- Si no existe `.trae/.ignore`, crearlo. Añadir `.trae/backups/` para que TraeCode no indexe ni procese el backup.

## Fase 2 — Creación de carpetas nuevas

- Validar que no existan conflictos de nombres, rutas ni sobrescrituras. Si hay conflicto: detener y notificar de inmediato.
- Crear las carpetas nuevas con permisos idénticos a las carpetas originales.
- Confirmar la creación de cada carpeta y registrar su ruta completa en el log antes de migrar archivos.

## Fase 3 — Movimiento seguro de archivos

Para cada archivo de programación:

1. Copiar el archivo original a la nueva ruta, sin eliminar el original.
2. Comparar SHA-256 de la copia contra el hash original registrado.
3. Si coincide: registrar el movimiento en el log con ruta origen y destino.
4. Si no coincide: abortar, restaurar desde el backup interno y notificar.
5. Repetir individualmente. No procesar lotes.
6. Mantener los originales en la carpeta antigua hasta completar la verificación global.

## Fase 4 — Verificación global previa a eliminación

Escanear la nueva estructura y confirmar que:

- Todos los archivos originales están presentes en sus nuevas rutas.
- Los hashes verifican integridad total.
- No hay archivos faltantes, duplicados incorrectos ni rutas rotas.
- La compilación y pruebas básicas funcionan, sin errores de dependencia por rutas.

Después:

- Presentar al usuario un resumen detallado con resultados.
- Solicitar aprobación explícita para eliminar carpetas y archivos antiguos.

## Fase 5 — Eliminación final y cierre

- Solo con aprobación explícita: eliminar carpetas antiguas innecesarias y registrar cada eliminación en el log.
- Verificar integridad final: 100% de archivos presentes y sin corrupción.
- Generar informe final en `.trae/backups/YYYYMMDD-HHMMSS/informe-final.md` con: log de auditoría completo, verificaciones, ubicación del backup interno y resumen de cambios. Entregar al usuario.

## Aborto automático

Si ocurre cualquier error, fallo de integridad o conflicto en cualquier fase:

1. Detener todos los procesos inmediatamente.
2. Restaurar la estructura original desde el backup interno (`.trae/backups/`).
3. Notificar el error detallado al usuario.
4. No continuar hasta nueva revisión o instrucción.

## Checklist de cierre

- [ ] Backup interno con timestamp y SHA-256 verificados
- [ ] `.trae/backups/` añadido a `.trae/.ignore`
- [ ] Log de auditoría completo
- [ ] Carpetas nuevas validadas y con permisos equivalentes
- [ ] Copias individuales verificadas por hash
- [ ] Originales conservados hasta verificación global
- [ ] Pruebas de compilación/funcionamiento correctas
- [ ] Aprobación explícita del usuario
- [ ] Eliminaciones registradas
- [ ] Integridad final 100%
- [ ] Informe final entregado en `.trae/backups/`
