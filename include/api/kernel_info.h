/*
 * kernel_info.h — Información de aislamiento de CPU y características del kernel (F4).
 *
 *   F4: Función para detectar CPUs aisladas (isolcpus=) y configuración de tiempo real.
 *   RS-10: Interfaz FFI para acceder a información de aislamiento de CPU desde lenguajes de alto nivel (Mojo, Python, etc.).
 *
 *   Esta cabecera expone la información recopilada por kernel_probe() de manera
 *   segura para FFI, proporcionando el número de CPUs aisladas y su máscara.
 *
 *   El struct kernel_info_f4 es una versión simplificada y FFI-compatible del
 *   kernel_info_t interno, solo con los campos necesarios para detection de aislados.
 */

#ifndef KERNEL_INFO_H
#define KERNEL_INFO_H

#include <stdint.h>
#include <stdbool.h>

/* Max CPUs soportadas por la máscara (corresponde a CPU_SETSIZE típicamente 1024/8=128 bytes) */
#define MAX_F4_CPUS 32
#define MAX_F5_CPUS 32

/**
 * @struct kernel_info_f4
 * @brief Versión FFI-compatible de kernel_info_t con campos de aislamiento.
 *
 * Esta estructura es segura para pasar a través de FFI a lenguajes como Mojo,
 * Python, etc. Contiene solo los campos relevantes para detection de CPUs aisladas.
 *
 * Note: Esta es una versión simplificada (F4) del struct completo (F5).
 * Los campos F5 adicionales (frecuencia, topología, etc.) no están en F4.
 */
typedef struct {
    bool isolcpus_active;          /* true si isolcpus= estaba en cmdline del kernel */
    uint32_t isolated_cpu_count;   /* número de CPUs especificadas en isolcpus= */
    uint32_t isolated_cpus[MAX_F4_CPUS]; /* máscara de CPUs aisladas (hasta 32) */
} kernel_info_f4_t;

/**
 * @struct kernel_info_f5_t
 * @brief Versión completa y FFI-compatible de información de kernel.
 *
 * Esta estructura contiene toda la información recopilada por kernel_probe()
 * incluyendo topología, frecuencia, cache line, hyper-threading, NUMA, etc.
 * Es segura para pasar a través de FFI a lenguajes de alto nivel (Mojo, Python, etc.).
 */
typedef struct {
    bool isolcpus_active;          /* true si isolcpus= estaba en cmdline del kernel */
    uint32_t isolated_cpu_count;   /* número de CPUs especificadas en isolcpus= */
    uint32_t isolated_cpus[MAX_F5_CPUS]; /* máscara de CPUs aisladas (hasta 32) */

    /* --- F5: Características de hardware y topología --- */
    uint32_t cpu_frequency_mhz;    /* Frecuencia actual de CPU en MHz (0 = sin detectar) */
    uint32_t cache_line_size;      /* Tamaño de línea de caché en bytes */
    uint32_t num_online_cpus;      /* número de CPUs en línea/online */
    bool hyperthreading_enabled;   /* true si hyper-threading/SMT está activo */
    int32_t numa_node;             /* nodo NUMA actual (-1 = desconocido/único) */

    /* --- RS-10/RT: Configuración de tiempo real --- */
    bool nohz_full;                /* true si nohz_full= estaba en cmdline */
    bool rcu_nocbs;                /* true si rcu_nocbs= estaba en cmdline */
    bool preempt_rt;               /* true si PREEMPT_RT está activo */
    uint32_t support_level;        /* nivel de soporte (0=none, 1=basic, 2=RT, 3=full) */

    /* --- F5: Timestamp y timing --- */
    uint64_t timestamp_frequency_ns; /* Frecuencia del timer de timestamp en ns (typ. 1_000_000_000) */
} kernel_info_f5_t;

/**
 * @brief Obtiene información completa de kernel y hardware FFI-safe.
 *
 * Esta función combina kernel_probe() con detección adicional del sistema
 * para proporcionar toda la información necesaria para configuración óptima
 * de protocolos, Ethernet y núcleos de tiempo real.
 *
 * @param[out] info Puntero a estructura kernel_info_f5_t donde se
 *                  escribirá la información completa.
 * @return status_t SUCCESS si la información se obtuvo correctamente,
 *         ERROR_INVALID si el puntero es NULL, ERROR_CPU si falla la detección.
 *
 * @note La función lee /proc/cmdline para detectar isolcpus=, nohz_full=, rcu_nocbs=.
 *       También lee /proc/cpuinfo para frecuencia, cache line, topology.
 *       Si el kernel no tiene estos parámetros, los campos correspondientes
 *       se establecerán en valores seguros (false/0).
 *
 * @example
 * // Uso desde C:
 * kernel_info_f5_t info;
 * status_t s = kernel_get_info5(&info);
 * if (s == SUCCESS) {
 *     printf("Isolcpus: %s\n", info.isolcpus_active ? "yes" : "no");
 *     printf("CPUs online: %u\n", info.num_online_cpus);
 *     printf("Frecuencia CPU: %u MHz\n", info.cpu_frequency_mhz);
 *     printf("Línea de caché: %u bytes\n", info.cache_line_size);
 *     printf("Nivel soporte: %u\n", info.support_level);
 * }
 */
API status_t kernel_get_info5(kernel_info_f5_t* info);

#ifdef __cplusplus
extern "C" {
#endif

#endif /* KERNEL_INFO_H */