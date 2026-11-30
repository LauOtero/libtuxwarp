/*
 * tux_platform.h — Capa de abstracción de plataforma de libtuxwarp.
 *
 * PROPÓSITO
 *   Concentrar las divergencias entre Linux (glibc) y Darwin (macOS) en un
 *   único punto, de modo que el resto del código trabaje con un contrato
 *   POSIX común. En Linux la capa es transparente (delega en glibc); en Darwin
 *   aporta equivalentes reales de las primitivas ausentes.
 *
 * EQUIVALENCIAS DARWIN (evidencia empírica sobre MacOSX11.3 SDK)
 *   cpu_set_t / CPU_*        → bitmap compatible con la disposición de glibc.
 *   sched_setaffinity()      → thread_policy_set(THREAD_AFFINITY_POLICY).
 *   sched_getcpu()           → thread_policy_get(): devuelve la CPU fijada por
 *                              la pista de afinidad (0 si no hay ninguna).
 *   sched_getaffinity()      → sysctlbyname("hw.ncpu").
 *   clock_nanosleep(abs)     → nanosleep() iterativo sobre CLOCK_MONOTONIC.
 *   MCL_ONFAULT              → 0 (el flag no existe; mlockall carece de él).
 *   fdatasync()              → fsync().
 *
 * LIMITACIONES DECLARADAS (Darwin, sin equivalente)
 *   SCHED_DEADLINE, futex, eventfd, timerfd, AF_PACKET, ethtool, XDP, MSR.
 *   Estas rutas se desactivan en origen (degradación a ERROR_NOTSUP) y se
 *   documentan en el punto de uso. No afectan al determinismo del camino
 *   portable: la espera usa eventcount con spin acotado y sueño absoluto.
 *
 * IMPACTO EN WCET
 *   Darwin: sched_getcpu() deja de ser una syscall barata; se cachea por hilo
 *   en el llamante. tux_sleep_until_ns() introduce hasta un tick de nanosleep
 *   (≈ ±50 µs típico) respecto a clock_nanosleep en Linux. No hay malloc.
 */
#ifndef TUXWARP_PLATFORM_TUX_PLATFORM_H
#define TUXWARP_PLATFORM_TUX_PLATFORM_H

#include <stdint.h>
#include <stddef.h>
#include <time.h>
#include <sys/types.h>

#if defined(__linux__)
#define TUX_PLATFORM_LINUX 1
#else
#define TUX_PLATFORM_LINUX 0
#endif

#if defined(__APPLE__)
#define TUX_PLATFORM_APPLE 1
#else
#define TUX_PLATFORM_APPLE 0
#endif

/* ------------------------------------------------------------------------ */
/* Reloj monotónico portable (base CLOCK_MONOTONIC)                          */
/* ------------------------------------------------------------------------ */

/* Instante monotónico actual en nanosegundos. */
uint64_t tux_monotonic_ns(void);

/* Duerme hasta el instante absoluto `abs_ns` (base CLOCK_MONOTONIC).
 * Devuelve 0 al alcanzarlo, -1 ante error no reintentable. */
int tux_sleep_until_ns(uint64_t abs_ns);

/* ------------------------------------------------------------------------ */
/* Asignación alineada portable                                              */
/* ------------------------------------------------------------------------ */
/* Reserva `size` bytes con la alineación `alignment` (potencia de dos y
 * múltiplo de sizeof(void*)). Devuelve NULL ante error.
 *
 * Se implementa sobre posix_memalign(), presente tanto en glibc como en
 * macOS 10.6+, para eludir la disponibilidad de aligned_alloc() (macOS 10.15)
 * que rompe el deployment target 10.13 fijado por el toolchain Apple.
 *
 * USO EXCLUSIVO EN FASE DE INICIALIZACIÓN / AUTOTEST: nunca en rutas de
 * runtime. Conserva el determinismo (misma alineación de 64 B) y no altera
 * el WCET de los bucles críticos. */
void* tux_aligned_alloc(size_t alignment, size_t size);

/* Libera memoria obtenida con tux_aligned_alloc(). */
void tux_aligned_free(void* ptr);

#if TUX_PLATFORM_APPLE
/* ======================================================================== */
/* Capa de compatibilidad POSIX/Linux para Darwin                            */
/* ======================================================================== */

#include <unistd.h>
#include <errno.h>

/* --- cpu_set_t: reemplazo de glibc (1024 CPUs, misma disposición de bits).
 * Se reproduce el layout `unsigned long __bits[]` de glibc para que el código
 * que inspecciona el bitmap directamente siga siendo válido. */
#ifndef CPU_SETSIZE
#define CPU_SETSIZE 1024
#endif

typedef struct {
    unsigned long __bits[CPU_SETSIZE / (8 * (int)sizeof(unsigned long))];
} cpu_set_t;

#define TUX_CPU_WORD_BITS (8 * (int)sizeof(unsigned long))
#define TUX_CPU_WORDS     (CPU_SETSIZE / TUX_CPU_WORD_BITS)

#define CPU_ZERO(s) do {                                                   \
        cpu_set_t* _s = (s);                                               \
        for (size_t _i = 0; _i < (size_t)TUX_CPU_WORDS; _i++) {            \
            _s->__bits[_i] = 0UL;                                          \
        }                                                                  \
    } while (0)

#define CPU_SET(c, s) do {                                                 \
        size_t _c = (size_t)(c);                                           \
        (s)->__bits[_c / (size_t)TUX_CPU_WORD_BITS] |=                     \
            (1UL << (_c % (size_t)TUX_CPU_WORD_BITS));                     \
    } while (0)

#define CPU_CLR(c, s) do {                                                 \
        size_t _c = (size_t)(c);                                           \
        (s)->__bits[_c / (size_t)TUX_CPU_WORD_BITS] &=                     \
            ~(1UL << (_c % (size_t)TUX_CPU_WORD_BITS));                    \
    } while (0)

#define CPU_ISSET(c, s)                                                    \
    ((((const cpu_set_t*)(s))->__bits[(size_t)(c) / (size_t)TUX_CPU_WORD_BITS] \
      >> ((size_t)(c) % (size_t)TUX_CPU_WORD_BITS)) & 1UL)

static inline int tux_cpu_count(const cpu_set_t* s) {
    int n = 0;
    for (size_t i = 0; i < (size_t)TUX_CPU_WORDS; i++) {
        n += __builtin_popcountl(s->__bits[i]);
    }
    return n;
}
#define CPU_COUNT(s) tux_cpu_count(s)

/* --- Primitivas de planificación ausentes en Darwin ---------------------- */
int sched_getcpu(void);
int sched_setaffinity(pid_t pid, size_t cpusetsize, const cpu_set_t* mask);
int sched_getaffinity(pid_t pid, size_t cpusetsize, cpu_set_t* mask);

/* --- Banderas y funciones ausentes --------------------------------------- */
#ifndef MCL_ONFAULT
#define MCL_ONFAULT 0   /* mlockall() en Darwin no ofrece este flag */
#endif

#ifndef TUX_PLATFORM_NO_FDATASYNC
#define fdatasync(fd) fsync(fd)
#endif

#endif /* TUX_PLATFORM_APPLE */

#endif /* TUXWARP_PLATFORM_TUX_PLATFORM_H */
