#ifndef TUXWARP_HARDWARE_IRQ_H
#define TUXWARP_HARDWARE_IRQ_H

#include <stdint.h>
#include <stdbool.h>
#include "libtuxwarp/libtuxwarp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- */
/* Gestión de afinidad de IRQ para sistemas RT deterministas                 */
/* ------------------------------------------------------------------------- */
/*
 * En sistemas con CPUs aisladas (isolcpus=), las interrupciones de hardware
 * pueden ejecutarse en las CPUs aisladas y causar picos de latencia (WCET
 * spikes). Esta API permite:
 *   - Detectar IRQs activos y sus CPUs de afinidad actuales
 *   - Mover IRQs fuera de CPUs aisladas
 *   - Configurar smp_affinity para dispositivos de red, temporizadores, etc.
 *
 * Requiere CAP_SYS_ADMIN o root. En contenedores sin privilegios, las
 * operaciones fallarán con ERROR_NOTSUP y se documentará en logs.
 */

typedef struct {
    int irq;
    char name[64];
    cpu_set_t affinity;       /* CPUs donde puede ejecutarse este IRQ */
    uint64_t count;           /* contador de interrupciones (de /proc/interrupts) */
} irq_info_t;

typedef struct {
    irq_info_t* irqs;
    uint32_t count;
    uint32_t capacity;
} irq_table_t;

/* Inicializa tabla de IRQs leyendo /proc/interrupts. */
API status_t irq_table_init(irq_table_t* table);

/* Libera recursos de la tabla. */
API void irq_table_destroy(irq_table_t* table);

/* Mueve todos los IRQs que no sean de temporizador/reloj fuera de las CPUs
 * aisladas especificadas en `isolated`. Los IRQs de temporizador (LOC, TIMER,
 * PMI, IPI, RES, CAL, TLB, TRM, THR, MCE, MCP, HYP, HYPV, ERR, VRT, SBA, SMI)
 * se dejan en su sitio para no romper el tick del kernel.
 *
 * Devuelve número de IRQs movidos. */
API uint32_t irq_move_away_from_isolated(const irq_table_t* table,
                                         const cpu_set_t* isolated);

/* Mueve un IRQ específico a las CPUs en `target_affinity`. */
API status_t irq_set_affinity(int irq, const cpu_set_t* target_affinity);

/* Obtiene la afinidad actual de un IRQ. */
API status_t irq_get_affinity(int irq, cpu_set_t* out_affinity);

/* Imprime tabla de IRQs para diagnóstico. */
API void irq_table_print(const irq_table_t* table);

/* ------------------------------------------------------------------------- */
/* Detección de SMI (System Management Interrupt)                            */
/* ------------------------------------------------------------------------- */
/*
 * Los SMI son interrupciones no enmascarables que ejecutan firmware UEFI/BIOS
 * y pueden causar picos de latencia de decenas a cientos de microsegundos.
 * En Linux, se pueden detectar mediante:
 *   - /sys/firmware/acpi/interrupts/smi (contador de SMI)
 *   - MSR_SMI_COUNT (0x34) en x86 (requiere módulo msr)
 *   - Perf event PERF_COUNT_HW_CPU_CYCLES + analysis
 *
 * Esta API proporciona detección básica para monitorizar y alertar.
 */

typedef struct {
    uint64_t smi_count;       /* total SMI desde arranque */
    uint64_t smi_count_delta; /* delta desde última lectura */
    bool     msr_available;   /* MSR_SMI_COUNT legible */
    bool     acpi_available;  /* /sys/firmware/acpi/interrupts/smi legible */
} smi_info_t;

/* Inicializa detección de SMI. */
API status_t smi_init(smi_info_t* info);

/* Lee contadores actuales de SMI. */
API status_t smi_read(smi_info_t* info);

/* Imprime información de SMI. */
API void smi_print(const smi_info_t* info);

/* ------------------------------------------------------------------------- */
/* Monitor de DRAM refresh (aproximado)                                      */
/* ------------------------------------------------------------------------- */
/*
 * El refresh DRAM ocurre periódicamente (~64ms para refrescar todas las filas)
 * y puede causar latencia variable. En userspace no se puede controlar, pero
 * se puede estimar el impacto midiendo la varianza de latencia en ventanas
 * alineadas al período de refresh.
 *
 * Esta API proporciona un marcador para correlacionar picos de latencia.
 */

typedef struct {
    uint64_t estimated_period_ns;  /* ~64ms típico */
    uint64_t last_refresh_estimate_ns;
} dram_refresh_monitor_t;

/* Inicializa monitor de DRAM refresh. */
API void dram_refresh_monitor_init(dram_refresh_monitor_t* m);

/* Estima si el timestamp actual cae en una ventana de refresh probable.
 * Heurística: asume refresh cada 64ms, sin fase conocida. */
API bool dram_refresh_monitor_check(const dram_refresh_monitor_t* m,
                                    uint64_t timestamp_ns);

#ifdef __cplusplus
}
#endif

#endif /* TUXWARP_HARDWARE_IRQ_H */