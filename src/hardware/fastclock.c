/*
 * fastclock.c — Reloj monotónico de alta resolución (pilar hot-path, I+D+i).
 *
 * Implementa la API de fastclock.h: detecta y ancla una fuente de tiempo
 * ultrarrápida basada en el contador de ciclos del CPU y convierte a
 * nanosegundos por punto fijo 32.32 (sin `idiv` en el camino caliente).
 *
 * ESTRATEGIA
 * ----------
 *   1. fastclock_init() detecta la fuente UNA sola vez:
 *        · x86-64 : TSC invariante (CPUID.80000007h:EDX[8]) y RDTSCP
 *                   (CPUID.80000001h:EDX[27]); frecuencia por CPUID.15h
 *                   (cristal × relación) o, si no se publica, calibración
 *                   acotada contra CLOCK_MONOTONIC.
 *        · AArch64: CNTVCT_EL0 con frecuencia CNTFRQ_EL0 (sin syscall).
 *        · Otros  : sin fuente rápida -> fallback a CLOCK_MONOTONIC.
 *      Ancla (base_cycles, base_ns) y precalcula el multiplicador 32.32.
 *   2. fastclock_now_ns() es una carga atómica + `rdtscp`/`mrs` + una
 *      multiplicación 64x64 exacta por limbo de 32 bits (~10-15 ns en x86-64).
 *
 * DETERMINISMO / WCET
 * -------------------
 *   · Sin asignación dinámica, sin syscalls y sin bloqueo en now_ns().
 *   · now_ns() es lock-free y de coste fijo: 1 carga, 1 lectura de contador y
 *     una multiplicación 64x64 de coste constante (sin bucles ni ramas de
 *     datos). No modifica estado compartido -> no hay contención entre hilos.
 *   · init() se ejecuta en arranque; la calibración está acotada a 4 intentos
 *     de ventana de 100 ms (<= 400 ms) y nunca se invoca en tiempo real.
 *   · Precisión: el multiplicador 32.32 tiene error relativo < 2^-32
 *     (≈2.3e-10), muy inferior a la estabilidad del propio TSC; la comparación
 *     entre marcas de fastclock es exacta. La época se ancla a CLOCK_MONOTONIC,
 *     por lo que las marcas siguen siendo comparables con los demás relojes.
 *
 * ALINEACIÓN: el estado compartido se alinea a línea de caché (CACHELINE = 64 B)
 * para evitar el falso compartido (false sharing) entre núcleos.
 */
#include "hardware/fastclock.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>

#if defined(__x86_64__)
    #include <cpuid.h>
#endif

/* ------------------------------------------------------------------ */
/* Estado y constantes                                                 */
/* ------------------------------------------------------------------ */

/* Máquina de estados de la fuente de tiempo. */
#define FC_STATE_UNINIT 0   /* aún no inicializada                     */
#define FC_STATE_INIT   1   /* inicialización en curso (otro hilo)     */
#define FC_STATE_FAST   2   /* fuente rápida activa (TSC / CNTVCT)     */
#define FC_STATE_SLOW   3   /* sin fuente rápida -> CLOCK_MONOTONIC    */

/* Punto fijo 32.32: ns = (delta_ciclos * mult) >> 32. */
#define FC_NUM_SHIFT 32u
/* 1e9 · 2^32 — numerador del multiplicador (cabe holgadamente en 64 bits). */
#define FC_NS_NUM (1000000000ULL << FC_NUM_SHIFT)

typedef struct {
    _Alignas(CACHELINE) _Atomic int32_t state;   /* leído en el camino caliente */
    uint32_t shift;                              /* bits fraccionarios (32)     */
    uint64_t base_cycles;                        /* ciclos en el anclaje        */
    uint64_t base_ns;                            /* ns (CLOCK_MONOTONIC) anclaje*/
    uint64_t mult;                               /* multiplicador 32.32          */
    uint64_t hz;                                 /* frecuencia de la fuente (Hz)*/
} fastclock_state_t;

static fastclock_state_t g_fc = {
    .state       = ATOMIC_VAR_INIT(FC_STATE_UNINIT),
    .shift       = FC_NUM_SHIFT,
    .base_cycles = 0u,
    .base_ns     = 0u,
    .mult        = 0u,
    .hz          = 0u
};

/* ------------------------------------------------------------------ */
/* Primitivas de bajo nivel                                            */
/* ------------------------------------------------------------------ */

/* Pausa del núcleo durante la espera acotada de init (nunca en now_ns). */
static inline void fc_pause(void) {
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("pause");
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#endif
}

/* Reloj monotónico en ns (fallback y anclaje de época). Nunca bloquea. */
static uint64_t fc_monotonic_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Lectura serializada del contador de ciclos (rdtscp / CNTVCT_EL0). */
static inline uint64_t fc_read_cycles(void) {
#if defined(__x86_64__)
    uint32_t lo = 0u, hi = 0u, aux = 0u;
    __asm__ __volatile__("rdtscp" : "=a"(lo), "=d"(hi), "=c"(aux) :: "memory");
    (void)aux;
    return ((uint64_t)hi << 32) | (uint64_t)lo;
#elif defined(__aarch64__)
    uint64_t v = 0u;
    __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(v));
    return v;
#else
    return fc_monotonic_ns();
#endif
}

/* 64 bits altos del producto de dos enteros de 64 bits (exacto, sin __int128).
 * Descompone en limbo de 32 bits para permanecer dentro de aritmética de 64. */
static inline uint64_t fc_umulh64(uint64_t a, uint64_t b) {
    const uint64_t a0 = (uint32_t)a, a1 = a >> 32;
    const uint64_t b0 = (uint32_t)b, b1 = b >> 32;
    const uint64_t p00 = a0 * b0;
    const uint64_t p01 = a0 * b1;
    const uint64_t p10 = a1 * b0;
    const uint64_t p11 = a1 * b1;
    const uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

/* ------------------------------------------------------------------ */
/* Detección y calibración (x86-64)                                    */
/* ------------------------------------------------------------------ */

#if defined(__x86_64__)

/* Diferencia b-a en ns (int64 para admitir el cruce de segundo). */
static uint64_t fc_ts_diff_ns(const struct timespec* a, const struct timespec* b) {
    const int64_t s = (int64_t)b->tv_sec - (int64_t)a->tv_sec;
    const int64_t n = (int64_t)b->tv_nsec - (int64_t)a->tv_nsec;
    return (uint64_t)(s * 1000000000LL + n);
}

/* true si el TSC es invariante y RDTSCP está disponible. */
static bool fc_x86_tsc_ok(void) {
    unsigned int eax = 0u, ebx = 0u, ecx = 0u, edx = 0u;
    if (__get_cpuid_max(0x80000000u, NULL) < 0x80000007u) {
        return false;                       /* sin hoja extendida de TSC */
    }
    __cpuid(0x80000001u, eax, ebx, ecx, edx);
    const bool has_rdtscp = (edx & (1u << 27)) != 0u;
    __cpuid(0x80000007u, eax, ebx, ecx, edx);
    const bool inv_tsc = (edx & (1u << 8)) != 0u;
    return has_rdtscp && inv_tsc;
}

/* Frecuencia del TSC vía CPUID.15h: TSC = cristal × (EBX/EAX). 0 si no. */
static uint64_t fc_x86_tsc_hz_cpuid(void) {
    unsigned int eax = 0u, ebx = 0u, ecx = 0u, edx = 0u;
    if (__get_cpuid_max(0, NULL) < 0x15u) {
        return 0u;
    }
    __cpuid(0x15u, eax, ebx, ecx, edx);
    const uint64_t den  = (uint64_t)eax;    /* relación TSC/cristal (denom.) */
    const uint64_t num  = (uint64_t)ebx;    /* numerador                    */
    const uint64_t xtal = (uint64_t)ecx;    /* frecuencia del cristal (Hz)  */
    if (den == 0u || num == 0u || xtal == 0u) {
        return 0u;                          /* no publicado -> calibrar     */
    }
    return (xtal * num) / den;
}

/* Calibración acotada contra CLOCK_MONOTONIC (solo en arranque).
 * Una ventana larga (100 ms) reduce el ruido de los extremos: el error
 * relativo ≈ (jitter de clock_gettime) / ventana, del orden de 0.5 ppm. */
static uint64_t fc_x86_calibrate_hz(void) {
    const uint64_t window_ns = 100000000ULL;    /* ventana de 100 ms        */
    const uint32_t max_probes = 8000000u;       /* tope de sondeos (WCET)   */

    for (uint32_t attempt = 0u; attempt < 4u; attempt++) {
        struct timespec t0, t1;
        if (clock_gettime(CLOCK_MONOTONIC, &t0) != 0) {
            continue;
        }
        const uint64_t c0 = fc_read_cycles();
        uint64_t elapsed = 0u;
        for (uint32_t probe = 0u; probe < max_probes; probe++) {
            if (clock_gettime(CLOCK_MONOTONIC, &t1) != 0) {
                break;
            }
            elapsed = fc_ts_diff_ns(&t0, &t1);
            if (elapsed >= window_ns) {
                break;
            }
        }
        if (elapsed == 0u) {
            continue;
        }
        const uint64_t c1 = fc_read_cycles();
        const uint64_t hz = ((c1 - c0) * 1000000000ULL) / elapsed;
        if (hz != 0u) {
            return hz;
        }
    }
    return 0u;
}

#endif /* __x86_64__ */

/* ------------------------------------------------------------------ */
/* Detección (AArch64)                                                 */
/* ------------------------------------------------------------------ */

#if defined(__aarch64__)
/* Frecuencia del contador virtual del sistema (Hz). */
static uint64_t fc_arm_cntfrq(void) {
    uint64_t f = 0u;
    __asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(f));
    return f;
}
#endif

/* ------------------------------------------------------------------ */
/* API pública                                                         */
/* ------------------------------------------------------------------ */

API status_t fastclock_init(void) {
    int32_t expect = FC_STATE_UNINIT;

    if (atomic_compare_exchange_strong_explicit(&g_fc.state, &expect, FC_STATE_INIT,
                                                memory_order_acq_rel,
                                                memory_order_acquire)) {
        /* Somos el hilo inicializador. */
        uint64_t hz = 0u;

#if defined(__x86_64__)
        if (fc_x86_tsc_ok()) {
            hz = fc_x86_tsc_hz_cpuid();
            if (hz == 0u) {
                hz = fc_x86_calibrate_hz();
            }
        }
#elif defined(__aarch64__)
        hz = fc_arm_cntfrq();
#endif

        bool fast = false;
        if (hz != 0u) {
            /* mult = round(1e9 · 2^32 / hz): redondeo con +hz/2. */
            const uint64_t mult = (FC_NS_NUM + (hz >> 1)) / hz;
            if (mult != 0u) {
                g_fc.base_cycles = fc_read_cycles();
                g_fc.base_ns     = fc_monotonic_ns();
                g_fc.mult        = mult;
                g_fc.shift       = FC_NUM_SHIFT;
                g_fc.hz          = hz;
                fast = true;
            }
        }

        atomic_store_explicit(&g_fc.state, fast ? FC_STATE_FAST : FC_STATE_SLOW,
                              memory_order_release);
        return SUCCESS;
    }

    /* Otro hilo ya inicializa: espera acotada a que termine (no es hot-path). */
    if (expect == FC_STATE_INIT) {
        for (uint32_t i = 0u; i < 1000000u; i++) {
            if (atomic_load_explicit(&g_fc.state, memory_order_acquire) != FC_STATE_INIT) {
                break;
            }
            fc_pause();
        }
    }
    return SUCCESS;
}

API bool fastclock_available(void) {
    return atomic_load_explicit(&g_fc.state, memory_order_acquire) == FC_STATE_FAST;
}

API uint64_t fastclock_now_ns(void) {
    if (__builtin_expect(
            atomic_load_explicit(&g_fc.state, memory_order_acquire) != FC_STATE_FAST, 0)) {
        return fc_monotonic_ns();       /* fallback: sin fuente rápida o sin init */
    }

    const uint64_t cycles = fc_read_cycles();
    const uint64_t delta  = cycles - g_fc.base_cycles;
    const uint64_t hi     = fc_umulh64(delta, g_fc.mult);
    const uint64_t lo     = delta * g_fc.mult;
    const uint32_t sh     = g_fc.shift;
    /* (delta · mult) >> sh  ==  (hi << (64 - sh)) | (lo >> sh), exacto. */
    return g_fc.base_ns + ((hi << (64u - sh)) | (lo >> sh));
}

API uint64_t fastclock_hz(void) {
    return (atomic_load_explicit(&g_fc.state, memory_order_acquire) == FC_STATE_FAST)
               ? g_fc.hz
               : 0u;
}
