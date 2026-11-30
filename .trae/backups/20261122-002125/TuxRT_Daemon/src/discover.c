/*
 * discover.c — Topología y capacidades del sistema (solo lectura).
 *
 * En Linux lee /proc y /sys; en otras plataformas (Darwin) devuelve valores
 * seguros para que el backend degrade. Sin asignación dinámica: búferes en pila
 * y bucles acotados. WCET: acotado por el tamaño de los ficheros leídos.
 */
#define _POSIX_C_SOURCE 200809L

#include "discover.h"
#include "tuxrtd/tuxrtd_proto.h" /* TUXRTD_MAX_CPUS */

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#if defined(__linux__)
#include <fcntl.h>
#include <unistd.h>
#include <sys/statfs.h>
/* Magic de cgroup v2 (linux/magic.h): evita incluir el header del kernel. */
#ifndef CGROUP2_SUPER_MAGIC
#define CGROUP2_SUPER_MAGIC 0x63677270
#endif
#endif

/* -------------------------------------------------------------------------- */
/* Parser de listas de CPU: "0", "1,3", "2-5", "0,2-4,7"                       */
/* -------------------------------------------------------------------------- */
static uint32_t parse_cpu_list(const char* s, uint32_t* out, uint32_t cap)
{
    uint32_t n = 0u;
    const char* p = s;

    while (p != NULL && *p != '\0' && n < cap) {
        /* Salta separadores. */
        while (*p == ',' || *p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }

        /* Primer extremo. */
        unsigned long lo = 0ul;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            lo = lo * 10ul + (unsigned long)(*p - '0');
            p++;
            digits++;
        }
        if (digits == 0) {
            /* Token no numérico: se descarta hasta el siguiente separador. */
            while (*p != '\0' && *p != ',' && *p != ' ') {
                p++;
            }
            continue;
        }

        unsigned long hi = lo;
        if (*p == '-') {
            p++;
            unsigned long v = 0ul;
            int d2 = 0;
            while (*p >= '0' && *p <= '9') {
                v = v * 10ul + (unsigned long)(*p - '0');
                p++;
                d2++;
            }
            if (d2 > 0) {
                hi = v;
            }
        }

        if (hi < lo) {
            unsigned long tmp = lo;
            lo = hi;
            hi = tmp;
        }
        /* Cota de sanidad: evita bucles no acotados ante entrada corrupta. */
        if (hi > 4095ul) {
            hi = 4095ul;
        }

        for (unsigned long c = lo; c <= hi && n < cap; c++) {
            out[n++] = (uint32_t)c;
        }
    }
    return n;
}

/* -------------------------------------------------------------------------- */
/* Implementación Linux                                                        */
/* -------------------------------------------------------------------------- */
#if defined(__linux__)

uint32_t tuxrtd_discover_online_cpus(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) {
        return 0u;
    }
    return (uint32_t)n;
}

static int read_file_into(const char* path, char* buf, size_t cap, size_t* out_len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    size_t off = 0u;
    for (;;) {
        if (off >= cap - 1u) {
            break;
        }
        ssize_t r = read(fd, buf + off, cap - 1u - off);
        if (r < 0) {
            (void)close(fd);
            return -1;
        }
        if (r == 0) {
            break;
        }
        off += (size_t)r;
    }
    buf[off] = '\0';
    (void)close(fd);
    if (out_len != NULL) {
        *out_len = off;
    }
    return 0;
}

uint32_t tuxrtd_discover_isolated_cpus(uint32_t* out, uint32_t cap)
{
    if (out == NULL || cap == 0u) {
        return 0u;
    }

    char buf[4096];
    if (read_file_into("/proc/cmdline", buf, sizeof buf, NULL) != 0) {
        return 0u;
    }

    const char* p = strstr(buf, "isolcpus=");
    if (p == NULL) {
        return 0u;
    }
    p += strlen("isolcpus=");

    /* Termina en espacio (o fin). */
    char list[512];
    size_t i = 0u;
    while (p[i] != '\0' && p[i] != ' ' && p[i] != '\n' && i < sizeof list - 1u) {
        list[i] = p[i];
        i++;
    }
    list[i] = '\0';
    return parse_cpu_list(list, out, cap);
}

#else /* !__linux__ */

uint32_t tuxrtd_discover_online_cpus(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) {
        return 0u;
    }
    return (uint32_t)n;
}

uint32_t tuxrtd_discover_isolated_cpus(uint32_t* out, uint32_t cap)
{
    (void)out;
    (void)cap;
    return 0u; /* XNU no aísla núcleos. */
}

#endif /* __linux__ */

/* -------------------------------------------------------------------------- */
/* Conjuntos de CPUs: utilidades                                               */
/* -------------------------------------------------------------------------- */

/* ¿Está `v` en `a[0..n)`? Búsqueda lineal acotada (n ≤ TUXRTD_MAX_CPUS). */
static int cpu_in(const uint32_t* a, uint32_t n, uint32_t v)
{
    for (uint32_t i = 0u; i < n; i++) {
        if (a[i] == v) {
            return 1;
        }
    }
    return 0;
}

/* Hilos hermanos SMT (sysfs `thread_siblings_list`). Sin SMT o sin sysfs
 * devuelve {cpu}, de modo que el llamante nunca se queda sin resultado. */
uint32_t tuxrtd_discover_smt_siblings(uint32_t cpu, uint32_t* out, uint32_t cap)
{
    if (out == NULL || cap == 0u) {
        return 0u;
    }
#if defined(__linux__)
    char path[96];
    (void)snprintf(path, sizeof path,
                   "/sys/devices/system/cpu/cpu%u/topology/thread_siblings_list",
                   (unsigned)cpu);
    char buf[256];
    if (read_file_into(path, buf, sizeof buf, NULL) == 0) {
        uint32_t n = parse_cpu_list(buf, out, cap);
        if (n > 0u) {
            return n;
        }
    }
#endif
    out[0] = cpu;
    return 1u;
}

/* -------------------------------------------------------------------------- */
/* Máscara de afinidad hex -> lista de CPUs                                    */
/* -------------------------------------------------------------------------- */
#define TUXRTD_MASK_WORDS 4u /* hasta 128 CPUs (4 palabras de 32 bits) */

static uint32_t parse_hex_mask(const char* s, uint32_t* out, uint32_t cap)
{
    uint32_t words[TUXRTD_MASK_WORDS];
    for (uint32_t i = 0u; i < TUXRTD_MASK_WORDS; i++) {
        words[i] = 0u;
    }
    if (s != NULL) {
        uint32_t tmp[TUXRTD_MASK_WORDS];
        for (uint32_t i = 0u; i < TUXRTD_MASK_WORDS; i++) {
            tmp[i] = 0u;
        }
        /* Formato del kernel: palabras de 32 bits en hex separadas por comas,
         * de la más significativa (izquierda) a la menos (derecha). */
        const char* p = s;
        uint32_t nw = 0u;
        while (*p != '\0' && nw < TUXRTD_MASK_WORDS) {
            uint32_t v = 0u;
            int digits = 0;
            for (;;) {
                char c = *p;
                uint32_t d;
                if (c >= '0' && c <= '9') {
                    d = (uint32_t)(c - '0');
                } else if (c >= 'a' && c <= 'f') {
                    d = (uint32_t)(c - 'a' + 10);
                } else if (c >= 'A' && c <= 'F') {
                    d = (uint32_t)(c - 'A' + 10);
                } else {
                    break;
                }
                v = (v << 4) | d;
                p++;
                digits++;
            }
            if (digits > 0) {
                tmp[nw++] = v;
            }
            if (*p == ',') {
                p++;
            } else {
                break;
            }
        }
        for (uint32_t i = 0u; i < nw; i++) {
            words[i] = tmp[nw - 1u - i];
        }
    }
    uint32_t n = 0u;
    for (uint32_t w = 0u; w < TUXRTD_MASK_WORDS && n < cap; w++) {
        uint32_t bits = words[w];
        for (uint32_t b = 0u; b < 32u && n < cap; b++) {
            if ((bits & ((uint32_t)1u << b)) != 0u) {
                out[n++] = w * 32u + b;
            }
        }
    }
    return n;
}

/* CPUs con afinidad de IRQ actual (barrido acotado de /proc/irq 0..1023). */
static uint32_t scan_irq_cpus(uint32_t* out, uint32_t cap)
{
    uint32_t n = 0u;
#if defined(__linux__)
    for (int irq = 0; irq < 1024 && n < cap; irq++) {
        char path[64];
        (void)snprintf(path, sizeof path, "/proc/irq/%d/smp_affinity", irq);
        char buf[64];
        if (read_file_into(path, buf, sizeof buf, NULL) != 0) {
            continue;
        }
        uint32_t cpus[TUXRTD_MAX_CPUS];
        uint32_t nc = parse_hex_mask(buf, cpus, (uint32_t)TUXRTD_MAX_CPUS);
        for (uint32_t i = 0u; i < nc && n < cap; i++) {
            if (!cpu_in(out, n, cpus[i])) {
                out[n++] = cpus[i];
            }
        }
    }
#else
    (void)out;
    (void)cap;
#endif
    return n;
}

/* -------------------------------------------------------------------------- */
/* Conjunto housekeeping: CPUs que NUNCA deben aislarse                        */
/* -------------------------------------------------------------------------- */
uint32_t tuxrtd_discover_housekeeping_cpus(uint32_t* out, uint32_t cap)
{
    if (out == NULL || cap == 0u) {
        return 0u;
    }
    uint32_t n = 0u;

    /* Núcleo físico de CPU0 (CPU0 + hermanos SMT): núcleo de periféricos. */
    uint32_t sib[8];
    uint32_t ns = tuxrtd_discover_smt_siblings(0u, sib, 8u);
    for (uint32_t i = 0u; i < ns && n < cap; i++) {
        if (!cpu_in(out, n, sib[i])) {
            out[n++] = sib[i];
        }
    }
    if (n == 0u) {
        out[n++] = 0u; /* salvaguarda: CPU0 nunca se aísla */
    }

    /* CPUs que hoy atienden IRQ de dispositivo. */
    uint32_t irq[TUXRTD_MAX_CPUS];
    uint32_t ni = scan_irq_cpus(irq, (uint32_t)TUXRTD_MAX_CPUS);
    for (uint32_t i = 0u; i < ni && n < cap; i++) {
        if (!cpu_in(out, n, irq[i])) {
            out[n++] = irq[i];
        }
    }
    return n;
}

/* -------------------------------------------------------------------------- */
/* Selección de núcleos FÍSICOS completos, de mayor a menor índice             */
/* -------------------------------------------------------------------------- */
/* Añade a `out` los hilos de hasta `n_cores` núcleos físicos cuyos hilos no
 * pertenezcan a housekeeping (nunca se parte un núcleo compartido con él).
 * Devuelve el número de CPUs añadidas. Bucles acotados por `total`. */
static uint32_t select_cores(uint32_t* out, uint32_t cap, uint32_t total,
                             uint32_t n_cores,
                             const uint32_t* hk, uint32_t nhk)
{
    uint32_t n = 0u;     /* CPUs recogidas */
    uint32_t cores = 0u; /* núcleos físicos elegidos */

    for (uint32_t idx = total; idx > 0u && cores < n_cores; idx--) {
        uint32_t c = idx - 1u;
        if (cpu_in(hk, nhk, c) || cpu_in(out, n, c)) {
            continue;
        }

        uint32_t sib[8];
        uint32_t ns = tuxrtd_discover_smt_siblings(c, sib, 8u);

        /* No aislar parcialmente un núcleo cuyos hilos incluyan housekeeping. */
        int blocked = 0;
        for (uint32_t i = 0u; i < ns; i++) {
            if (cpu_in(hk, nhk, sib[i])) {
                blocked = 1;
                break;
            }
        }
        if (blocked) {
            continue;
        }

        uint32_t added = 0u;
        for (uint32_t i = 0u; i < ns && n < cap; i++) {
            uint32_t s = sib[i];
            if (s >= total || cpu_in(hk, nhk, s) || cpu_in(out, n, s)) {
                continue;
            }
            out[n++] = s;
            added++;
        }
        if (added > 0u) {
            cores++;
        }
    }
    return n;
}

uint32_t tuxrtd_discover_recommend(uint32_t* out, uint32_t cap, uint32_t n_cores)
{
    if (out == NULL || cap == 0u) {
        return 0u;
    }
    if (n_cores == 0u) {
        n_cores = (uint32_t)TUXRTD_RT_CORES_DEFAULT;
    }

    /* 1) Si el arranque ya aisló CPUs (isolcpus=), se respetan tal cual. */
    uint32_t iso = tuxrtd_discover_isolated_cpus(out, cap);
    if (iso > 0u) {
        return iso;
    }

    uint32_t total = tuxrtd_discover_online_cpus();
    if (total <= 1u) {
        return 0u; /* Sistema de 1 CPU: nada que aislar. */
    }
    if (total > (uint32_t)TUXRTD_MAX_CPUS) {
        total = (uint32_t)TUXRTD_MAX_CPUS;
    }

    /* 2) Nunca aislar CPU0 ni las CPUs con IRQ de periféricos. */
    uint32_t hk[TUXRTD_MAX_CPUS];
    uint32_t nhk = tuxrtd_discover_housekeeping_cpus(hk, (uint32_t)TUXRTD_MAX_CPUS);

    uint32_t n = select_cores(out, cap, total, n_cores, hk, nhk);

    /* 3) Si el criterio de IRQ excluyó todo (IRQ repartidas por irqbalance),
     *    reintenta excluyendo únicamente el núcleo de CPU0. */
    if (n == 0u) {
        uint32_t hk0[8];
        uint32_t nhk0 = tuxrtd_discover_smt_siblings(0u, hk0, 8u);
        if (nhk0 == 0u) {
            hk0[0] = 0u;
            nhk0 = 1u;
        }
        n = select_cores(out, cap, total, n_cores, hk0, nhk0);
    }
    return n;
}

int tuxrtd_discover_cgroup_v2(void)
{
#if defined(__linux__)
    struct statfs s;
    if (statfs("/sys/fs/cgroup", &s) != 0) {
        return 0;
    }
    return (s.f_type == (long)CGROUP2_SUPER_MAGIC) ? 1 : 0;
#else
    return 0;
#endif
}

int tuxrtd_discover_cgroup_writable(void)
{
#if defined(__linux__)
    if (!tuxrtd_discover_cgroup_v2()) {
        return 0;
    }
    if (access("/sys/fs/cgroup/cgroup.controllers", W_OK) != 0) {
        return 0;
    }
    return 1;
#else
    return 0;
#endif
}
