Informe final — Detección adaptativa de núcleos en tuxrtd
========================================================
Fecha: 2026-11-22
Backup interno: .trae/backups/20261122-002125/TuxRT_Daemon/
Integridad del backup: SHA-256 VERIFICADA (27/27 archivos idénticos)

REQUISITO
---------
"El tuxrtd tiene que detectar todo lo referente a lo que tiene que configurar.
Lo normal es aislar 2 cores: uno para libtuxwarp (si se usa EtherTux/EtherCAT) y
otro para tuxrt (daemon de control de máquinas CNC/láser/plasma/impresión 3D, que
corre en un core aislado de tiempo real). Dada esta configuración, tuxrtd tiene
que adaptarse al número de cores del procesador y NUNCA aislar el core que
controla ratón, teclado, periféricos, etc., para evitar cuelgues."

CAMBIOS REALIZADOS
------------------
1. src/discover.h / src/discover.c (ya implementados antes del backup)
   - TUXRTD_RT_CORES_DEFAULT = 2 (libtuxwarp + tuxrt).
   - tuxrtd_discover_smt_siblings(): núcleo físico completo vía sysfs.
   - tuxrtd_discover_housekeeping_cpus(): CPU0+hermanos + CPUs con IRQ.
   - tuxrtd_discover_recommend(out, cap, n_cores): nueva política.
     · Respeta isolcpus= si existe.
     · Elige hasta n_cores núcleos físicos completos, de mayor a menor índice.
     · Excluye siempre housekeeping (nunca aísla el núcleo de periféricos).
     · Reintento con solo-CPU0-excluido si el criterio de IRQ no deja elegibles.

2. src/profile.h / src/profile.c
   - tuxrtd_plan_build(): nuevo parámetro `uint32_t n_cores` (tras n_cpus).
   - Se pasa a tuxrtd_discover_recommend(); mensaje `why` actualizado.

3. src/server.h / src/server.c
   - tuxrtd_config_t: nuevo campo `uint32_t rt_cores`.
   - Global `g_rt_cores` fijado desde cfg en tuxrtd_server_run().
   - reconcile() pasa g_rt_cores a tuxrtd_plan_build().

4. src/daemon_main.c
   - Nueva opción CLI `--rt-cores N` (def. 0 => 2 núcleos). Documentada en --help.

5. tests/
   - test_discover.c: 3 args; + casos SMT/housekeeping/n_cores.
   - test_profile.c: nueva firma en todas las llamadas; + caso n_cores explícito.
   - test_integration.c: inicializa cfg.rt_cores.

6. docs/ARQUITECTURA.md (§6) y README.md (opciones): comportamiento nuevo.

IMPACTO EN DETERMINISMO / WCET
------------------------------
- discover: solo lectura de sysfs/procfs; sin malloc; bucles acotados
  (0..1023 IRQ, ≤128 CPUs, ≤8 hilos SMT). Coste O(IRQ_scan) una vez por
  reconcile(), en el plano de configuración (no es ruta de tiempo real).
- El aislamiento sigue siendo un mecanismo del kernel (cgroup cpuset); el
  cambio NO altera la ruta de datos de libtuxwarp ni de tuxrt.
- Efecto en caché: se seleccionan núcleos físicos completos (todos los hilos
  SMT), evitando que un hilo hermano del núcleo aislado siga atendiendo trabajo
  del sistema (mejora la localidad y la predictibilidad).

VERIFICACIÓN
------------
- Compilación: `cmake --build build/linux-x86_64 --clean-first` LIMPIA bajo
  -Wall -Wextra -Werror -Wpedantic. Sin warnings.
- Tests: ctest 5/5 PASS (proto, registry, profile, discover, integration).
- CLI: `tuxrtd --help` muestra `--rt-cores N`.

NO SE ELIMINÓ NINGÚN ARCHIVO. No hay acciones de borrado pendientes de aprobación.
Rollback: copiar de vuelta los archivos desde el backup si fuera necesario.
