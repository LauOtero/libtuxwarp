#ifndef POWER_H
#define POWER_H

#include <stdint.h>
#include <stdbool.h>
#include "libtuxwarp/libtuxwarp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- */
/* Gestión de estados de energía CPU (C-states, P-states, DMA latency)       */
/* ------------------------------------------------------------------------- */
/*
 * En sistemas RT deterministas, los C-states profundos (C2, C3, C6) causan
 * latencia de despertar de 15-50 µs en CPUs modernas (Zen 2 ~15-25 µs).
 *
 * Esta API permite:
 *   - Bloquear C-states profundos via /dev/cpu_dma_latency (escribe 0)
 *   - Consultar latencia DMA actual permitida
 *   - Configurar governor de frecuencia (performance vs powersave)
 *
 * Requiere CAP_SYS_ADMIN o root. En contenedores sin privilegios, las
 * operaciones fallarán con ERROR_NOTSUP y se documentará en logs.
 */

/* Handle opaco para el bloqueo de latencia DMA.
 * Se usa RAII: power_dma_latency_lock() -> usa el sistema -> power_dma_latency_unlock() */
typedef struct power_dma_latency_handle {
    int fd;                 /* fd de /dev/cpu_dma_latency, -1 si no abierto */
    uint32_t previous_ns;   /* valor previo para restaurar (opcional) */
} power_dma_latency_handle_t;

/* Bloquea C-states profundos escribiendo 0 en /dev/cpu_dma_latency.
 *
 * Esto impide que los núcleos entren en C2/C3/C6, eliminando latencia
 * de despertar (~15-25 µs en Zen 2, ~10-20 µs en Skylake, ~5-15 µs en ARM Neoverse).
 *
 * El bloqueo se mantiene mientras el fd esté abierto (referenciado por handle).
 * Al cerrar (power_dma_latency_unlock), el kernel restaura la latencia anterior.
 *
 * Devuelve SUCCESS si se bloqueó, ERROR_NOTSUP si no hay permisos/device,
 * ERROR_IO si falla la escritura. */
API status_t power_dma_latency_lock(power_dma_latency_handle_t* handle);

/* Libera el bloqueo de latencia DMA (cierra el fd).
 * El kernel restaura automáticamente la latencia anterior. */
API void power_dma_latency_unlock(power_dma_latency_handle_t* handle);

/* Lee la latencia DMA actual permitida (en nanosegundos).
 * Devuelve 0 si no hay límite (C-states permitidos), >0 si hay límite. */
API uint32_t power_dma_latency_current_ns(void);

/* Configura el governor de frecuencia CPU.
 * governor: "performance" (máximo), "powersave" (mínimo), "schedutil" (ondemand).
 * Aplica a todos los CPUs online. Requiere root/CAP_SYS_ADMIN. */
API status_t power_set_governor(const char* governor);

/* Obtiene el governor actual del CPU 0 (representativo). */
API const char* power_get_governor(void);

/* Desactiva turbo boost / P-state boost (x86: /sys/devices/system/cpu/intel_pstate/no_turbo
 * o amd_pstate, ARM: cpufreq boost). Requiere root. */
API status_t power_disable_turbo(void);

/* ------------------------------------------------------------------------- */
/* Utilidades de seguridad para benchmarks RT                                */
/* ------------------------------------------------------------------------- */

/* Verifica que el throttling RT del kernel está activo (sched_rt_runtime_us > 0).
 * Si está desactivado (-1), un bucle SCHED_FIFO puede congelar el sistema.
 * Devuelve true si throttling activo (seguro), false si desactivado (peligroso). */
API bool power_rt_throttling_active(void);

/* Calcula el máximo de hilos RT seguros para el sistema.
 * Deja al menos 2 CPUs libres para el OS (housekeeping, RCU, SSH, etc.).
 * total_cpus: sysconf(_SC_NPROCESSORS_ONLN)
 * isolated_count: CPUs en isolcpus= (del kernel_info_t)
 * Devuelve: min(isolated_count, total_cpus - 2) */
API uint32_t power_max_safe_rt_threads(uint32_t total_cpus, uint32_t isolated_count);

#ifdef __cplusplus
}
#endif

#endif /* POWER_H */