/*
 * discover.h — Descubrimiento de topología y del conjunto de CPUs dedicadas.
 *
 * Todo el descubrimiento es de solo lectura (sysfs/proc/sysctl) y sin asignación
 * dinámica. En plataformas sin los nodos esperados devuelve valores seguros
 * (0) para que el llamante degrade.
 */
#ifndef TUXRTD_DISCOVER_H
#define TUXRTD_DISCOVER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Perfiles objetivo típicos: un núcleo físico para libtuxwarp (EtherTux/EtherCAT)
 * y otro para el daemon de control `tuxrt`. Si no se especifica, se aíslan 2. */
#define TUXRTD_RT_CORES_DEFAULT 2u

/* Número de CPUs en línea. */
uint32_t tuxrtd_discover_online_cpus(void);

/* CPUs ya aisladas en el arranque (isolcpus= en /proc/cmdline). Devuelve el
 * número copiado a `out` (máx. `cap`). En no-Linux devuelve 0. */
uint32_t tuxrtd_discover_isolated_cpus(uint32_t* out, uint32_t cap);

/* Hilos hermanos (SMT/hyperthreading) de `cpu`, incluido `cpu`. Sin sysfs de
 * topología devuelve únicamente {cpu}. Número copiado a `out` (máx. `cap`). */
uint32_t tuxrtd_discover_smt_siblings(uint32_t cpu, uint32_t* out, uint32_t cap);

/* Conjunto de CPUs que NUNCA deben aislarse: el núcleo físico de CPU0 (que por
 * defecto atiende ratón/teclado/periféricos) y las CPUs que hoy tienen afinidad
 * de IRQ de dispositivo. Devuelve el número copiado a `out` (máx. `cap`). */
uint32_t tuxrtd_discover_housekeeping_cpus(uint32_t* out, uint32_t cap);

/* Conjunto recomendado de CPUs dedicadas a tiempo real.
 *   - Si el arranque ya aisló CPUs (`isolcpus=`), las respeta tal cual.
 *   - Si no, elige hasta `n_cores` NÚCLEOS FÍSICOS COMPLETOS (todos sus hilos
 *     SMT) partiendo de los índices más altos, excluyendo siempre el conjunto
 *     housekeeping (nunca se aísla el núcleo de periféricos de CPU0).
 *   - `n_cores == 0` usa TUXRTD_RT_CORES_DEFAULT (2).
 * Devuelve el número de CPUs copiado a `out` (máx. `cap`). */
uint32_t tuxrtd_discover_recommend(uint32_t* out, uint32_t cap, uint32_t n_cores);

/* ¿El sistema soporta cgroup v2 unificado con el controlador `cpuset`? */
int tuxrtd_discover_cgroup_v2(void);

/* ¿Se puede abrir/crear el cgroup de partición aislada (requiere privilegio)? */
int tuxrtd_discover_cgroup_writable(void);

#ifdef __cplusplus
}
#endif

#endif /* TUXRTD_DISCOVER_H */
