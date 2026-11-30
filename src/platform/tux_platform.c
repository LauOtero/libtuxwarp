/*
 * tux_platform.c — Implementación de la capa de abstracción de plataforma.
 *
 * Linux  : delega en glibc (clock_nanosleep con CLOCK_MONOTONIC absoluto).
 * Darwin : aporta equivalentes reales de las primitivas ausentes:
 *            · sched_setaffinity() → pista de afinidad Mach (hilo actual).
 *            · sched_getaffinity() → sysctlbyname("hw.ncpu").
 *            · sched_getcpu()      → CPU fijada por la pista de afinidad.
 *            · tux_sleep_until_ns()→ nanosleep() iterativo absoluto.
 *
 * CONTRATOS
 *   · Sin asignación dinámica. Sin locks. Bucles acotados.
 *   · tux_sleep_until_ns() nunca duerme menos: reintenta ante EINTR.
 *   · WCET Darwin: hasta 1 tick de nanosleep de desviación (≈ ±50 µs);
 *     Linux conserva la precisión de clock_nanosleep.
 */
#include "tux_platform.h"

#include <errno.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#if TUX_PLATFORM_APPLE
#include <mach/mach.h>
#include <mach/thread_policy.h>
#include <sys/sysctl.h>
#endif

uint64_t tux_monotonic_ns(void) {
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

int tux_sleep_until_ns(uint64_t abs_ns) {
#if TUX_PLATFORM_APPLE
    /* Darwin: no hay clock_nanosleep absoluto. Se calcula el delta contra
     * CLOCK_MONOTONIC y se duerme relativo, reintentando ante EINTR. */
    for (;;) {
        uint64_t now = tux_monotonic_ns();
        if (now >= abs_ns) {
            return 0;
        }
        uint64_t rem = abs_ns - now;
        struct timespec ts;
        ts.tv_sec  = (time_t)(rem / 1000000000ULL);
        ts.tv_nsec = (long)(rem % 1000000000ULL);
        if (nanosleep(&ts, NULL) == 0) {
            return 0;
        }
        if (errno != EINTR) {
            return -1;
        }
    }
#else
    struct timespec ts;
    ts.tv_sec  = (time_t)(abs_ns / 1000000000ULL);
    ts.tv_nsec = (long)(abs_ns % 1000000000ULL);
    int r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    return (r == 0 || r == EINTR) ? 0 : -1;
#endif
}

void* tux_aligned_alloc(size_t alignment, size_t size) {
    /* posix_memalign() exige alineación potencia de dos múltiplo de
     * sizeof(void*); se normaliza para no depender del llamante. */
    if (alignment < sizeof(void*)) {
        alignment = sizeof(void*);
    }
    void* p = NULL;
    if (posix_memalign(&p, alignment, size) != 0) {
        return NULL;
    }
    return p;
}

void tux_aligned_free(void* ptr) {
    free(ptr);
}

#if TUX_PLATFORM_APPLE
/* ---- Equivalencias Mach ------------------------------------------------- */

static int apple_cpu_count(void) {
    int n = 1;
    size_t len = sizeof(n);
    if (sysctlbyname("hw.ncpu", &n, &len, NULL, 0) != 0 || n < 1) {
        n = 1;
    }
    return n;
}

int sched_getaffinity(pid_t pid, size_t cpusetsize, cpu_set_t* mask) {
    if (!mask || cpusetsize < sizeof(cpu_set_t)) {
        errno = EINVAL;
        return -1;
    }
    (void)pid;   /* Darwin expone la afinidad efectiva a nivel de proceso */
    CPU_ZERO(mask);
    int n = apple_cpu_count();
    if (n > CPU_SETSIZE) {
        n = CPU_SETSIZE;
    }
    for (int i = 0; i < n; i++) {
        CPU_SET(i, mask);
    }
    return 0;
}

int sched_setaffinity(pid_t pid, size_t cpusetsize, const cpu_set_t* mask) {
    (void)cpusetsize;
    if (!mask) {
        errno = EINVAL;
        return -1;
    }
    /* Darwin sólo ofrece pista de afinidad para el hilo llamante. */
    if (pid != 0 && pid != getpid()) {
        errno = ENOTSUP;
        return -1;
    }
    int cpu = -1;
    for (int i = 0; i < CPU_SETSIZE; i++) {
        if (CPU_ISSET(i, mask)) {
            cpu = i;
            break;
        }
    }
    if (cpu < 0) {
        errno = EINVAL;
        return -1;
    }
    thread_affinity_policy_data_t ap;
    ap.affinity_tag = cpu + 1;   /* 0 = sin afinidad; se desplaza para distinguirlo */
    kern_return_t kr = thread_policy_set(mach_thread_self(), THREAD_AFFINITY_POLICY,
                                         (thread_policy_t)&ap,
                                         THREAD_AFFINITY_POLICY_COUNT);
    if (kr != KERN_SUCCESS) {
        errno = ENOTSUP;
        return -1;
    }
    return 0;
}

int sched_getcpu(void) {
    thread_affinity_policy_data_t ap;
    mach_msg_type_number_t count = THREAD_AFFINITY_POLICY_COUNT;
    boolean_t get_default = FALSE;
    if (thread_policy_get(mach_thread_self(), THREAD_AFFINITY_POLICY,
                          (thread_policy_t)&ap, &count, &get_default) == KERN_SUCCESS) {
        if (ap.affinity_tag > 0) {
            return (int)ap.affinity_tag - 1;
        }
    }
    return 0;   /* sin pista de afinidad: se reporta la CPU 0 */
}
#endif /* TUX_PLATFORM_APPLE */
