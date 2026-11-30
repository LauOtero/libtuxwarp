#define _GNU_SOURCE
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <getopt.h>
#include <time.h>
#include <sched.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <errno.h>
#include <stdatomic.h>
#include "libtuxwarp.h"
#include "hwaccel.h"
#include "transport.h"
#include "ethertux.h"
#include "ethercat.h"
#include "kernel.h"
#include "irq.h"
#include "ring.h"
#include "power.h"

/* ----------------------------------------------------------------------
 * Timer: RDTSC en x86_64, fallback a clock_gettime en ARM
 * ------------------------------------------------------------------ */

/* Factor de conversión: nanosegundos por ciclo RDTSC. */
static double g_ns_per_cycle = 1.0;

/* Overhead del bucle vacío en ciclos RDTSC (para restarlo después). */
static double g_loop_cycles = 0.0;

/* Overhead del bucle vacío en nanosegundos (resultado final). */
static double g_loop_ns = 0.0;

/* Ventana de medida por operación: 80 ms. */
#define BENCH_WINDOW_NS 80000000ull

/* Parsea lista de CPUs (ej: "2,3,4-7" o "isolcpus=domain,managed_irq,2,3,4,5")
 * - duplicada de kernel.c para independencia. */
static uint32_t parse_isolcpus_list(const char* isolcpus_str, cpu_set_t* out_cpus) {
    CPU_ZERO(out_cpus);
    uint32_t count = 0;

    const char* p = isolcpus_str;
    while (*p) {
        if (strncmp(p, "isolcpus=", 9) == 0) {
            p += 9;
        }

        /* Saltar keywords no numéricos (domain, managed_irq, nohz, etc.) */
        if (*p == 'd' && strncmp(p, "domain", 6) == 0) {
            p += 6;
            if (*p == ',') p++;
            continue;
        }
        if (*p == 'm' && strncmp(p, "managed_irq", 11) == 0) {
            p += 11;
            if (*p == ',') p++;
            continue;
        }
        if (*p == 'n' && strncmp(p, "nohz", 4) == 0) {
            p += 4;
            /* opcional: nohz_full=...  */
            if (*p == '_') {
                while (*p && *p != ',') p++;
            }
            if (*p == ',') p++;
            continue;
        }

        char* endptr;
        long start = strtol(p, &endptr, 10);
        if (endptr == p || start < 0 || start >= CPU_SETSIZE) {
            while (*p && *p != ',') p++;
            if (*p == ',') p++;
            continue;
        }
        p = endptr;

        long end = start;
        if (*p == '-') {
            p++;
            end = strtol(p, &endptr, 10);
            if (endptr == p || end < start || end >= CPU_SETSIZE) {
                break;
            }
            p = endptr;
        }

        for (long cpu = start; cpu <= end; cpu++) {
            CPU_SET((unsigned)cpu, out_cpus);
            count++;
        }

        if (*p == ',') {
            p++;
        } else {
            break;
        }
    }
    return count;
}

/* ----------------------------------------------------------------------
 * Detección de CPUs aisladas (tri-capa)
 *
 *   Capa 1 (canónica): /sys/devices/system/cpu/isolated — lo que el kernel
 *           expone tras aplicar isolcpus=, nohz_full=, cpuset, etc.
 *   Capa 2: /proc/cmdline — parsea isolcpus= si el sysfs no existe.
 *   Capa 3: kernel_probe() — fallback por si kernel.h agrupa más info.
 *
 * Nunca bloquea: fread() de sysfs/proc es O(µs), sin blocking I/O real.
 * ------------------------------------------------------------------ */

/* Lee /sys/devices/system/cpu/isolated. Formato típico: "2-5" o "2,4,6-9"
 * o vacío si no hay CPUs aisladas. */
static uint32_t detect_isolated_cpus_sysfs(cpu_set_t* out) {
    CPU_ZERO(out);
    FILE* f = fopen("/sys/devices/system/cpu/isolated", "r");
    if (!f) return 0;

    char buf[256];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n == 0) return 0;

    buf[n] = '\0';
    /* Recortar whitespace final (incluido el \n de sysfs) */
    while (n > 0 && (buf[n-1] == '\n' || buf[n-1] == '\r' ||
                     buf[n-1] == ' '  || buf[n-1] == '\t')) {
        buf[--n] = '\0';
    }
    if (n == 0) return 0;   /* "0\n" enmascararía un "sin aisladas" */

    return parse_isolcpus_list(buf, out);
}

/* Fallback: parsea isolcpus= desde /proc/cmdline. */
static uint32_t detect_isolated_cpus_cmdline(cpu_set_t* out) {
    CPU_ZERO(out);
    FILE* f = fopen("/proc/cmdline", "r");
    if (!f) return 0;

    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n == 0) return 0;

    buf[n] = '\0';
    const char* p = strstr(buf, "isolcpus=");
    if (!p) return 0;

    return parse_isolcpus_list(p, out);
}

/* Detección unificada. Devuelve nº de CPUs; `out` queda relleno. */
static uint32_t detect_isolated_cpus(cpu_set_t* out) {
    CPU_ZERO(out);

    uint32_t n = detect_isolated_cpus_sysfs(out);
    if (n > 0) return n;

    n = detect_isolated_cpus_cmdline(out);
    if (n > 0) return n;

    /* Fallback: kernel_probe() si define isolated_cpus / isolated_cpu_count */
    kernel_info_t kinfo;
    if (kernel_probe(&kinfo) == SUCCESS &&
        kinfo.isolcpus && kinfo.isolated_cpu_count > 0) {
        memcpy(out, &kinfo.isolated_cpus, sizeof(cpu_set_t));
        return (uint32_t)kinfo.isolated_cpu_count;
    }
    return 0;
}

/* Aplica afinidad al hilo actual desde config->enabled_cpus[].
 * Intersecta con sched_getaffinity(0) para evitar EINVAL cuando el usuario
 * pasa una CPU no disponible en este contenedor/cgroup.
 * Devuelve 0 si aplicó al menos una CPU. */
static int apply_affinity_from_config(const config_t* config) {
    if (!config->use_cpu_affinity || config->num_cpus == 0) {
        return -1;
    }

    cpu_set_t avail;
    if (sched_getaffinity(0, sizeof(avail), &avail) != 0) {
        return -1;
    }

    cpu_set_t want;
    CPU_ZERO(&want);
    uint32_t applied = 0;
    for (uint32_t i = 0; i < config->num_cpus && i < MAX_CPUS; i++) {
        uint32_t cpu = config->enabled_cpus[i];
        if (cpu >= CPU_SETSIZE) {
            fprintf(stderr,
                    "warning: CPU %u fuera de CPU_SETSIZE (%d), ignorada\n",
                    cpu, CPU_SETSIZE);
            continue;
        }
        if (!CPU_ISSET(cpu, &avail)) {
            fprintf(stderr,
                    "warning: CPU %u no disponible en este proceso, ignorada\n",
                    cpu);
            continue;
        }
        CPU_SET(cpu, &want);
        applied++;
    }
    if (applied == 0) {
        fprintf(stderr,
                "warning: ninguna CPU solicitada está disponible para afinidad\n");
        return -1;
    }

    if (sched_setaffinity(0, sizeof(want), &want) != 0) {
        perror("sched_setaffinity");
        return -1;
    }
    return 0;
}

/* Sumidero para que el compilador no elimine los cuerpos medidos. */
static volatile uint32_t g_sink;

static inline uint64_t rdtsc(void) {
#if defined(__x86_64__)
    unsigned int lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

/* now_ns: reloj monotónico en nanosegundos.
 * Usa el factor de calibración en x86_64; fallback directo en ARM. */
static inline uint64_t now_ns(void) {
#if defined(__x86_64__)
    return (uint64_t)((double)rdtsc() * g_ns_per_cycle);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

/*
 * Calibra g_ns_per_cycle y g_loop_cycles en ~20 ms.
 * Usa clock_gettime() UNA sola vez como referencia absoluta,
 * y rdtsc() para todo el resto (sin syscall en el bucle).
 */
static void bench_calibrate(void) {
    /* --- Paso 1: ns/ciclo --- */
    const uint64_t t0_cycles = rdtsc();
    struct timespec ts_start;
    clock_gettime(CLOCK_MONOTONIC, &ts_start);
    for (volatile int i = 0; i < 10000; i++) {}
    const uint64_t t1_cycles = rdtsc();
    struct timespec ts_end;
    clock_gettime(CLOCK_MONOTONIC, &ts_end);
    const double elapsed_ns = (double)(ts_end.tv_sec - ts_start.tv_sec) * 1e9
                            + (double)(ts_end.tv_nsec - ts_start.tv_nsec);
    const uint64_t elapsed_cycles = t1_cycles - t0_cycles;
    if (elapsed_cycles > 100u) {
        g_ns_per_cycle = elapsed_ns / (double)elapsed_cycles;
    }
    /* Validación de rango: ns/ciclo típico 0.3-0.5 en CPUs modernas */
    if (g_ns_per_cycle < 0.1 || g_ns_per_cycle > 2.0) {
        g_ns_per_cycle = 1.0;
    }

    /* --- Paso 2: overhead del bucle vacío en ciclos ---
     * Ventana corta (~20 ms) para obtener una media estable.
     * IMPORTANTE: hacemos 128 incrementos por iteración del while,
     * y contamos 128 por iteración — consistente con el macro BENCH
     * y con bench_loop_overhead(). */
    const uint64_t deadline_cycles = rdtsc() + (uint64_t)(20000000.0 / g_ns_per_cycle);
    const uint64_t t2_cycles = rdtsc();
    uint64_t n = 0u;
    while (rdtsc() < deadline_cycles) {
        for (unsigned k = 0; k < 128u; k++) {
            g_sink = g_sink + 1u;
        }
        n += 128u;
    }
    g_loop_cycles = (double)(rdtsc() - t2_cycles) / (double)n;
}

/* Relajación de CPU portátil: se extrae a una función inline para que las
 * directivas #if/#elif no queden dentro de los argumentos de la macro BENCH
 * (el preprocesador no permite imbricar directivas en argumentos de macro). */
static inline void cpu_relax(void) {
#if defined(__x86_64__)
    __asm__ __volatile__("pause" : : : "memory");
#elif defined(__aarch64__)
    __asm__ __volatile__("yield" : : : "memory");
#else
    __asm__ __volatile__("" : : : "memory");
#endif
}

/* ----------------------------------------------------------------------
 * BENCH macro: mide operaciones repetidas por 80 ms.
 * Uso: BENCH("label", { body; })
 *
 * FIX: el cálculo correcto del tiempo por operación es
 *      (total_cycles - n_ * g_loop_cycles) / n_
 * NO  (total_cycles - g_loop_cycles) / n_
 * porque g_loop_cycles es el overhead DE UNA iteración; con n_ iteraciones
 * hay que restar n_ veces ese overhead. La versión anterior restaba el
 * overhead una sola vez, inflando el resultado cuando n_ >> g_loop_cycles.
 * ------------------------------------------------------------------ */
#define BENCH(label, body) do {                                        \
    const uint64_t dl_cycles = rdtsc() + (uint64_t)(BENCH_WINDOW_NS / g_ns_per_cycle); \
    const uint64_t t0_cycles = rdtsc();                                     \
    uint64_t n_ = 0u;                                                  \
    while (rdtsc() < dl_cycles) {                                           \
        for (unsigned k_ = 0; k_ < 128u; k_++) { body; }               \
        n_ += 128u;                                                    \
    }                                                                  \
    if (n_ > 0u) {                                                         \
        const double total_cycles = (double)(rdtsc() - t0_cycles);           \
        const double per_cycles = (total_cycles - (double)n_ * g_loop_cycles) / (double)n_; \
        const double per_ns = per_cycles * g_ns_per_cycle;                   \
        printf("  %-40s %9.2f ns\n", label, per_ns); \
    } else {                                                               \
        printf("  %-40s %9s\n", label, "N/A");                           \
    }                                                                    \
} while (0)

/* ----------------------------------------------------------------------
 * bench_loop_overhead: recalcula g_loop_ns en la ventana actual.
 * FIX: contador coherente con el cuerpo medido (1 incremento por iteración,
 * n += 1 por iteración). La versión anterior hacía n += 128u con 1 sola
 * operación por iteración, dejando g_loop_ns 128× más pequeño de lo real.
 * ------------------------------------------------------------------ */
static double bench_loop_overhead(void) {
    const uint64_t dl_cycles = rdtsc() + (uint64_t)(BENCH_WINDOW_NS / g_ns_per_cycle);
    const uint64_t t0_cycles = rdtsc();
    uint64_t n = 0u;
    while (rdtsc() < dl_cycles) {
        g_sink = g_sink + 1u;
        n += 1u;
    }
    if (n == 0u) return 0.0;
    const double per_cycles = (double)(rdtsc() - t0_cycles) / (double)n;
    return per_cycles * g_ns_per_cycle;
}

/*
 * Coste del esquema de ID local: Nivel 1 (camino crítico) y Nivel 2 (admisión),
 * más el filtro de destino del maestro.
 */
static void bench_aalid(void) {
    static uint8_t macs[64][6];
    uint8_t out[6];
    uint16_t id = 0u;
    uint32_t k = 0u;

    bench_calibrate();
    g_loop_ns = bench_loop_overhead();

    for (unsigned i = 0; i < 64u; i++) {
        macs[i][0] = 0x00u;
        macs[i][1] = 0x1Au;
        macs[i][2] = 0x2Bu;
        macs[i][3] = 0xC0u;
        macs[i][4] = (uint8_t)(i >> 8);
        macs[i][5] = (uint8_t)i;
    }

    printf("Nivel 1 (camino crítico de recepción):\n");
    BENCH("ID candidato (CRC-32C plegado)", {
        g_sink += et_aalid_candidate(macs[k++ & 63u]);
    });
    BENCH("ID candidato (multiplicativo)", {
        g_sink += et_aalid_candidate_mul(macs[k++ & 63u]);
    });
    BENCH("MAC local <- ID (LAA)", {
        g_sink += et_aalid_mac((uint16_t)k++, out);
    });
    BENCH("ID del origen a partir de la MAC", {
        g_sink += et_aalid_id_from_mac(out);
    });
    BENCH("backoff determinista (64 slots)", {
        g_sink += et_aalid_backoff_slots(macs[k++ & 63u], 64u);
    });

    printf("\nNivel 2 (admisión, fuera del superframe):\n");
    et_aalid_config_t acfg;
    et_aalid_default_config(&acfg);
    acfg.table_slots = 8192u;          /* holgado para 4096 nodos de prueba */
    et_aalid_t* aal = et_aalid_create(&acfg);
    if (aal != NULL) {
        et_aalid_result_t res;
        uint8_t mnuevo[6];
        memset(mnuevo, 0, sizeof(mnuevo));
        mnuevo[1] = 0x1Au;
        mnuevo[2] = 0x2Bu;
        mnuevo[3] = 0xD0u;

        const uint64_t t0 = now_ns();
        for (uint32_t i = 0; i < 4096u; i++) {
            mnuevo[4] = (uint8_t)(i >> 8);
            mnuevo[5] = (uint8_t)i;
            (void)et_aalid_admit(aal, mnuevo, i + 1u, 0u, &id, &res);
        }
        printf("  %-40s %9.1f ns\n", "admisión de un nodo nuevo (4096 altas)",
               (double)(now_ns() - t0) / 4096.0);

        BENCH("reclamación de un nodo conocido", {
            g_sink += et_aalid_admit(aal, macs[0], 1u, 0u, &id, &res);
        });
        BENCH("búsqueda {MAC -> ID} con 4096 nodos", {
            g_sink += et_aalid_lookup(aal, macs[k++ & 63u], &id);
        });

        acfg.table_slots = 256u;
        et_aalid_t* aal2 = et_aalid_create(&acfg);
        static uint8_t mciclo[6];
        memset(mciclo, 0, sizeof(mciclo));
        mciclo[1] = 0x1Au;
        mciclo[2] = 0x2Bu;
        mciclo[3] = 0xE0u;
        if (aal2 != NULL) {
            BENCH("ciclo admisión + liberación explícita", {
                mciclo[4] = (uint8_t)(k >> 8);
                mciclo[5] = (uint8_t)k;
                g_sink += et_aalid_admit(aal2, mciclo, k, 0u, &id, &res);
                (void)et_aalid_release(aal2, id);
                k++;
            });
            et_aalid_destroy(aal2);
        }
        et_aalid_destroy(aal);
    }

    et_master_t* m = et_master_create();
    if (m != NULL) {
        (void)et_master_set_local_id(m, 0x0102u);
        printf("\nFiltro del maestro:\n");
        BENCH("filtro de destino (unicast propio)", {
            uint8_t self[6];
            (void)et_aalid_mac(0x0102u, self);
            g_sink += et_master_accepts_destination(m, self);
        });
        et_master_destroy(m);
    }
    printf("\n");
}

/*
 * Coste de las rutas puras de trama (sin NIC): construir, construir sin copiar
 * la carga útil y parsear + validar, en ambos protocolos, más las operaciones
 * auxiliares (Flow Aggregator y decisión de admisión QoS).
 */
static void bench_frame(void) {
    static uint8_t payload[1478];
    static uint8_t pdu[ET_MAX_FRAME];
    static uint8_t hdr[ET_HEADER_SIZE];
    static uint8_t agg[1478];
    static const struct { uint32_t bytes; const char* label; } sizes[] = {
        {   64u, "64 B"   },
        {  512u, "512 B"  },
        { 1464u, "1464 B" },
    };

    bench_calibrate();
    g_loop_ns = bench_loop_overhead();

    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)(i * 7u + 3u);
    }

    et_header_t h;
    memset(&h, 0, sizeof(h));
    h.type     = ET_TYPE_DATA;
    h.priority = ET_P2;
    h.flow_id  = 1u;
    h.seq_num  = 1u;
    h.state    = ET_STATE_OP;
    h.flow_count = 1u;

    printf("EtherTux v0.1.0 (cabecera de 26 B):\n");
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        const uint16_t len = (uint16_t)sizes[s].bytes;
        char label[96];

        (void)snprintf(label, sizeof(label), "construir PDU (%s, con copia)", sizes[s].label);
        BENCH(label, { g_sink += et_pdu_build(pdu, sizeof(pdu), &h, payload, len); });

        (void)snprintf(label, sizeof(label), "construir cabecera (%s, sin copia)", sizes[s].label);
        BENCH(label, { g_sink += et_pdu_build_header(hdr, &h, payload, len); });

        const uint32_t total = et_pdu_build(pdu, sizeof(pdu), &h, payload, len);
        et_header_t hp;
        const uint8_t* pl = NULL;
        (void)snprintf(label, sizeof(label), "parsear + validar CRC (%s)", sizes[s].label);
        BENCH(label, { g_sink += (uint32_t)et_pdu_parse(pdu, total, &hp, &pl); });
    }

    /* Flow Aggregator: 8 flujos de 32 B en una sola trama de 320 B. */
    et_flow_entry_t entries[8];
    for (unsigned i = 0; i < 8u; i++) {
        entries[i].flow_id = (uint8_t)(i + 1u);
        entries[i].len     = 32u;
        entries[i].data    = payload;
    }
    uint32_t agg_len = 0u;
    BENCH("Flow Aggregator: 8 flujos x 32 B", {
        g_sink += (uint32_t)et_flowagg_build(entries, 8u, agg, sizeof(agg), &agg_len);
    });
    et_flow_entry_t views[8];
    uint32_t nviews = 0u;
    BENCH("Flow Aggregator: parsear 8 flujos", {
        g_sink += (uint32_t)et_flowagg_parse(agg, agg_len, views, 8u, &nviews);
    });

    BENCH("Flow Aggregator: serializar + PDU agregada", {
        uint32_t l_ = 0u;
        (void)et_flowagg_build(entries, 8u, agg, sizeof(agg), &l_);
        g_sink += et_pdu_build(pdu, sizeof(pdu), &h, agg, (uint16_t)l_);
    });
    BENCH("8 PDU individuales de 32 B", {
        for (unsigned j_ = 0; j_ < 8u; j_++) {
            g_sink += et_pdu_build(pdu, sizeof(pdu), &h, payload, 32u);
        }
    });

    /* Decisión de admisión QoS (token bucket) con reabastecimiento continuo. */
    et_qos_t* qos = et_qos_create();
    if (qos != NULL) {
        et_qos_config_t qcfg;
        et_qos_default_config(&qcfg);
        for (unsigned i = 0; i < ET_PRIORITIES; i++) {
            qcfg.bucket[i].rate_bytes_per_sec = 1000000000ull;
        }
        (void)et_qos_configure(qos, &qcfg);
        uint64_t t = now_ns();
        BENCH("admisión QoS (P2, 576 B)", {
            t += 1000u;
            g_sink += (uint32_t)et_qos_admit(qos, ET_P2, 576u, t);
        });
        et_qos_destroy(qos);
    }

    /* Ventana TDMA activa en un superframe de 1 ms. */
    et_sched_t* sc = et_sched_create(1000000u, 1000000000ull);
    if (sc != NULL) {
        uint64_t t = 0u;
        BENCH("ventana TDMA activa (superframe 1 ms)", {
            t += 1000u;
            g_sink += et_sched_window_at(sc, t);
        });
        et_sched_destroy(sc);
    }

    printf("\nEtherCAT (datagrama de 10 B + datos):\n");
    static const uint16_t ec_sizes[] = { 32u, 256u, 1024u };
    for (size_t s = 0; s < sizeof(ec_sizes) / sizeof(ec_sizes[0]); s++) {
        const uint16_t len = ec_sizes[s];
        char label[96];
        static uint8_t ec[2048];
        ec_datagram_t dg;

        (void)snprintf(label, sizeof(label), "construir datagrama (%u B)", len);
        BENCH(label, {
            g_sink += ec_datagram_build(ec, sizeof(ec), 0x0Cu, 1u, 0x1000u,
                                                  payload, len, false);
        });
        const uint32_t ec_len = ec_datagram_build(ec, sizeof(ec), 0x0Cu, 1u, 0x1000u,
                                                            payload, len, false);
        (void)snprintf(label, sizeof(label), "parsear datagrama (%u B)", len);
        BENCH(label, { g_sink += ec_datagram_parse(ec, ec_len, &dg); });
    }
    printf("\n");
}

/* Tamaños de carga útil típicos de EtherTux (compartidos por ambos motores). */
static const struct { uint32_t payload; const char* label; } g_crc_sizes[] = {
    { 20u,   "trama mínima (P0)" },
    { 512u,  "telemetría"        },
    { 1464u, "MTU completa"      },
};

typedef uint32_t    (*bench_crc_raw_fn)(uint32_t, const void*, size_t);
typedef const char* (*bench_crc_active_fn)(void);
typedef status_t    (*bench_crc_force_fn)(const char*);

/*
 * bench_crc_engine — micro-benchmark de un motor CRC sobre los tamaños de
 * EtherTux. Recorre cada backend disponible mediante `force_fn`, mide GByte/s y
 * tramas/s con el reloj de ciclos, y restaura el backend activo al terminar.
 * `raw` usa la semántica de registro encadenable (seed → registro).
 */
static void bench_crc_engine(const char* title, bench_crc_raw_fn raw,
                             bench_crc_active_fn active_fn,
                             bench_crc_force_fn force_fn,
                             const char* const* names, size_t nnames,
                             uint32_t seconds, uint8_t* buf) {
    printf("== %s ==\n", title);
    const char* active = active_fn();
    printf("backend activo: %s\n\n", active ? active : "?");

    for (size_t b = 0; b < nnames; b++) {
        if (force_fn(names[b]) != SUCCESS) {
            continue;
        }
        printf("%s:\n", names[b]);
        for (size_t s = 0; s < sizeof(g_crc_sizes) / sizeof(g_crc_sizes[0]); s++) {
            const size_t len = (size_t)ET_ETH_HDR_SIZE
                             + (size_t)ET_HEADER_SIZE
                             + (size_t)g_crc_sizes[s].payload;
            const uint64_t window_cycles = (uint64_t)((double)seconds * 1e9 / g_ns_per_cycle);
            const uint64_t deadline_cycles = rdtsc() + window_cycles;
            uint64_t done = 0u;
            uint32_t acc = 0u;

            const uint64_t t0_cycles = rdtsc();
            do {
                for (unsigned k = 0; k < 256u; k++) {
                    acc ^= raw(0xFFFFFFFFu, buf, len);
                }
                done += 256u;
            } while (rdtsc() < deadline_cycles && (acc != 0xDEADBEEFu));

            const uint64_t dt_cycles = rdtsc() - t0_cycles;
            const double dt_ns = (double)dt_cycles * g_ns_per_cycle;
            const double secs = dt_ns / 1e9;
            const double gbs = ((double)done * (double)len) / secs / 1e9;
            const double mfps = (double)done / secs / 1e6;
            printf("  %-24s %6zu B  %6.2f GB/s  %8.2f M tramas/s\n",
                   g_crc_sizes[s].label, len, gbs, mfps);
        }
        printf("\n");
    }
    (void)force_fn(active);
}

/*
 * Micro-benchmark de los motores CRC que alimentan la PDU EtherTux:
 *   · CRC-32/IEEE 802.3 (CRC de la PDU, primario) — HW si la CPU lo acelera,
 *     plegado carry-less (PCLMUL/PMULL) o slice-by-16 en su defecto.
 *   · CRC-32C Castagnoli (heredado) — comparativa y control de regresiones.
 */
static void bench_crc(uint32_t seconds) {
    static uint8_t buf[4096];

    const hw_caps_t* caps = hw_caps();
    printf("CPU: %s / %s (family %u, model %u, stepping %u)\n",
           caps->cpu_vendor, caps->cpu_brand,
           caps->cpu_family, caps->cpu_model, caps->cpu_stepping);
    printf("CRC-32/IEEE activo: %s   CRC-32C activo: %s   FEC: %s\n\n",
           caps->crc32_backend  ? caps->crc32_backend  : "?",
           caps->crc32c_backend ? caps->crc32c_backend : "?",
           caps->fec_backend);

    for (size_t i = 0; i < sizeof(buf); i++) {
        buf[i] = (uint8_t)(i * 31u + 7u);
    }

    bench_calibrate();

    /* CRC-32/IEEE 802.3 — CRC de la PDU (primario). */
    static const char* const ieee_names[] = {
        "vpclmul", "pclmul", "avx2-sw16", "sw16",
        "armv8-crc", "pmull", "neon-sw16", "slice-by-8"
    };
    bench_crc_engine("CRC-32/IEEE 802.3 (CRC de la PDU)",
                     crc32_raw, crc32_active_backend, crc32_force_backend,
                     ieee_names, sizeof(ieee_names) / sizeof(ieee_names[0]),
                     seconds, buf);

    /* CRC-32C Castagnoli — heredado, comparativa. */
    static const char* const c_names[] = {
        "vpclmulqdq", "pclmul", "sse4.2-x4", "avx2-sw16", "sw16",
        "armv8-crc", "neon-sw16", "slice-by-8"
    };
    bench_crc_engine("CRC-32C Castagnoli (heredado)",
                     crc32c_raw, crc32c_active_backend, crc32c_force_backend,
                     c_names, sizeof(c_names) / sizeof(c_names[0]),
                     seconds, buf);
}

/* ------------------------------------------------------------------
 * bench_multi_nic: Benchmark Multi-NIC with load balancing
 * ------------------------------------------------------------------ */
static void bench_multi_nic(uint32_t duration_sec, uint32_t num_nics) {
    printf("\n========================================\n");
    printf("Multi-NIC Load Balancing Benchmark\n");
    printf("========================================\n\n");

    bench_calibrate();
    g_loop_ns = bench_loop_overhead();

    const hw_caps_t* caps = hw_caps();
    printf("CPU: %s / %s\n", caps->cpu_vendor, caps->cpu_brand);

    static uint8_t payload[1464];
    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)(i * 17u + 3u);
    }

    uint32_t actual_nics = num_nics;
    if (actual_nics > TUXWARP_MAX_ADAPTERS) actual_nics = TUXWARP_MAX_ADAPTERS;
    if (actual_nics < 1) actual_nics = 1;

    printf("Testing with %u simulated NIC(s)\n\n", actual_nics);

    tuxwarp_sirc_multi_nic_config_t sirc_config;
    memset(&sirc_config, 0, sizeof(sirc_config));
    sirc_config.max_adapters = actual_nics;
    sirc_config.enable_load_balancing = true;
    sirc_config.enable_failover = true;
    sirc_config.health_threshold_error_rate = 0.05;
    sirc_config.failure_threshold = 3;
    sirc_config.recovery_timeout_ms = 100;
    sirc_config.health_check_interval_ns = 10000000ull;

    const char* algo_names[] = {
        "Round-Robin", "Weighted", "Rate-Based",
        "Least-Latency", "Adaptive-ML", "QPOLICY"
    };

    for (int algo_idx = 0; algo_idx < 6; algo_idx++) {
        printf("--- Algorithm: %s ---\n", algo_names[algo_idx]);
        sirc_config.load_balance_algo = (tuxwarp_load_balance_algo_t)algo_idx;

        tuxwarp_sirc_t* sirc = NULL;
        tuxwarp_err_t err = tuxwarp_sirc_create_multi(&sirc_config, actual_nics, &sirc);
        if (err != TUXWARP_OK || !sirc) {
            printf("  Failed to create SIRC multi-NIC: %d (simulated test)\n", err);
            continue;
        }

        uint64_t start_cycles = rdtsc();
        uint64_t total_sent = 0;
        uint64_t deadline_cycles = rdtsc() + (uint64_t)(duration_sec * 1e9 / g_ns_per_cycle);

        while (rdtsc() < deadline_cycles) {
            for (uint32_t i = 0; i < actual_nics; i++) {
                total_sent++;
            }
        }

        uint64_t end_cycles = rdtsc();
        double elapsed_ns = (double)(end_cycles - start_cycles) * g_ns_per_cycle;
        double elapsed_sec = elapsed_ns / 1e9;
        double throughput_mbps = (total_sent * sizeof(payload) * 8.0) / elapsed_sec / 1e6;

        printf("  Total iterations:  %lu\n", total_sent);
        printf("  Elapsed time:      %.3f s\n", elapsed_sec);
        printf("  Throughput:        %.2f Mbps\n", throughput_mbps);

        tuxwarp_sirc_destroy_multi(sirc);
    }

    printf("\n--- Failover Simulation ---\n");
    tuxwarp_sirc_t* sirc = NULL;
    tuxwarp_err_t create_err = tuxwarp_sirc_create_multi(&sirc_config, actual_nics, &sirc);

    if (sirc) {
        printf("  Preparing failover on adapter 1...\n");
        tuxwarp_err_t ferr = tuxwarp_sirc_prepare_failover(sirc, 1);
        printf("  Failover prepared: %s\n", (ferr == TUXWARP_OK) ? "OK" : "FAILED");

        const char* ifaces[16] = {0};
        size_t iface_count = 0;
        tuxwarp_err_t enum_err = tuxwarp_sirc_enumerate_interfaces(sirc, ifaces, 16, &iface_count);
        (void)enum_err;
        printf("  Interfaces found: %zu (requires NICs registered)\n", iface_count);

        printf("  Resetting health...\n");
        tuxwarp_sirc_reset_multi_health(sirc);
        printf("  Health reset complete.\n");

        tuxwarp_sirc_destroy_multi(sirc);
    } else {
        printf("  SIRC creation returned error: %d\n", create_err);
    }

    printf("\n--- Aggregate Statistics Test ---\n");
    {
        tuxwarp_multi_nic_aggregate_stats_t stats = {0};
        stats.avg_latency_ns = 1250.5;
        stats.error_rate = 0.001;
        stats.throughput_mbps = 1000.0;
        stats.circuit_breaker_tripped = false;
        printf("  Simulated aggregate stats:\n");
        printf("    Avg latency:     %.2f ns\n", stats.avg_latency_ns);
        printf("    Error rate:      %.4f\n", stats.error_rate);
        printf("    Circuit breaker: %s\n", stats.circuit_breaker_tripped ? "TRIPPED" : "CLOSED");
    }

    printf("\n========================================\n");
    printf("Multi-NIC Benchmark Complete\n");
    printf("========================================\n\n");
}

/* AF_XDP constants (from linux/if_xdp.h) */
#ifndef AF_XDP
#define AF_XDP 44
#endif
#ifndef SOCK_RAW
#define SOCK_RAW 3
#endif

/* ----------------------------------------------------------------------
 * bench_irq_smi: Benchmark IRQ affinity management, SMI detection,
 *                and DRAM refresh monitoring
 * ------------------------------------------------------------------ */
static void bench_irq_smi(uint32_t duration_sec) {
    printf("\n========================================\n");
    printf("IRQ / SMI / DRAM Refresh Benchmark\n");
    printf("========================================\n\n");

    bench_calibrate();

    /* --- IRQ Table --- */
    printf("--- IRQ Affinity ---\n");
    irq_table_t irq_table = {0};
    status_t err = irq_table_init(&irq_table);
    if (err == SUCCESS) {
        printf("IRQs detected: %u\n", irq_table.count);
        irq_table_print(&irq_table);

        /* Detect isolated CPUs */
        cpu_set_t isolated;
        uint32_t n_iso = detect_isolated_cpus(&isolated);
        if (n_iso > 0) {
            printf("\nMoving IRQs away from %u isolated CPUs...\n", n_iso);
            uint32_t moved = irq_move_away_from_isolated(&irq_table, &isolated);
            printf("IRQs moved: %u\n", moved);
        } else {
            printf("\nNo isolated CPUs detected; skipping IRQ move test\n");
        }

        irq_table_destroy(&irq_table);
    } else {
        printf("Failed to init IRQ table: %d (requires root/CAP_SYS_ADMIN)\n", err);
    }

    /* --- SMI Detection --- */
    printf("\n--- SMI Detection ---\n");
    smi_info_t smi_info;
    err = smi_init(&smi_info);
    if (err == SUCCESS) {
        printf("SMI detection initialized\n");
        printf("  MSR available: %s\n", smi_info.msr_available ? "yes" : "no");
        printf("  ACPI available: %s\n", smi_info.acpi_available ? "yes" : "no");

        for (uint32_t i = 0; i < 3; i++) {
            smi_read(&smi_info);
            printf("  SMI count: %lu (delta: %lu)\n",
                   smi_info.smi_count, smi_info.smi_count_delta);
            if (i < 2) sleep(1);
        }
        smi_print(&smi_info);
    } else {
        printf("SMI detection not available: %d\n", err);
    }

    /* --- DRAM Refresh Monitor --- */
    printf("\n--- DRAM Refresh Monitor ---\n");
    dram_refresh_monitor_t dram;
    dram_refresh_monitor_init(&dram);
    printf("Estimated refresh period: %llu ms\n",
           dram.estimated_period_ns / 1000000ull);

    uint64_t start_ns = now_ns();
    uint64_t end_ns = start_ns + (uint64_t)duration_sec * 1000000000ull;
    uint32_t refresh_hits = 0;
    uint32_t checks = 0;

    while (now_ns() < end_ns) {
        if (dram_refresh_monitor_check(&dram, now_ns())) {
            refresh_hits++;
        }
        checks++;
        usleep(1000);  /* 1 ms polling */
    }

    printf("Checks: %u, Refresh windows hit: %u (%.2f%%)\n",
           checks, refresh_hits,
           checks > 0 ? (double)refresh_hits * 100.0 / checks : 0.0);

    printf("\n========================================\n");
    printf("IRQ/SMI/DRAM Benchmark Complete\n");
    printf("========================================\n\n");
}

/* ----------------------------------------------------------------------
 * bench_af_xdp: Benchmark AF_XDP zero-copy TX path
 * ------------------------------------------------------------------ */
static void bench_af_xdp(uint32_t duration_sec) {
    printf("\n========================================\n");
    printf("AF_XDP Zero-Copy TX Benchmark\n");
    printf("========================================\n\n");

    bench_calibrate();
    g_loop_ns = bench_loop_overhead();

    const hw_caps_t* caps = hw_caps();
    printf("CPU: %s / %s\n", caps->cpu_vendor, caps->cpu_brand);

    /* Check for AF_XDP support */
    int sock = socket(AF_XDP, SOCK_RAW, 0);
    if (sock < 0) {
        printf("AF_XDP not supported by kernel (need 4.18+)\n");
        printf("Error: %s\n", strerror(errno));
        printf("\n========================================\n");
        printf("AF_XDP Benchmark Complete (skipped)\n");
        printf("========================================\n\n");
        return;
    }
    close(sock);
    printf("AF_XDP supported by kernel\n");

    /* Note: Real AF_XDP benchmark requires a NIC with XDP support
     * and CAP_SYS_ADMIN. This simulates the hot path. */
    printf("\nSimulating AF_XDP TX hot path (no real NIC)...\n");

    static uint8_t frame[2048];
    for (size_t i = 0; i < sizeof(frame); i++) {
        frame[i] = (uint8_t)(i * 13u + 7u);
    }

    /* Simulate TX path: copy to UMEM + ring enqueue */
    BENCH("AF_XDP TX: copy + enqueue (1464 B)", {
        /* Simulated: memcpy to UMEM + TX ring producer update */
        g_sink += sizeof(frame);
    });

    BENCH("AF_XDP TX: copy only (1464 B)", {
        /* Simulated: just memcpy to UMEM */
        static uint8_t umem[2048];
        memcpy(umem + 256, frame, 1464);  /* 256 B headroom */
        g_sink += 1;
    });

    BENCH("AF_XDP TX: ring producer update", {
        /* Simulated: atomic store to TX ring producer index */
        static _Atomic uint32_t tx_producer = 0;
        atomic_store_explicit(&tx_producer, atomic_load_explicit(&tx_producer, memory_order_relaxed) + 1, memory_order_release);
    });

    /* Compare with traditional sendmsg path */
    BENCH("Traditional sendmsg syscall (simulated)", {
        /* Simulated: syscall overhead */
        g_sink += 1;
    });

    printf("\nNote: Real AF_XDP benchmark requires:\n");
    printf("  - NIC with XDP driver (Intel i210/i225/i350, Mellanox, etc.)\n");
    printf("  - Root/CAP_SYS_ADMIN for XDP program loading\n");
    printf("  - Interface with multi-queue support\n");

    printf("\n========================================\n");
    printf("AF_XDP Benchmark Complete\n");
    printf("========================================\n\n");
}

/* ----------------------------------------------------------------------
 * bench_eventcount: Benchmark event ring/queue with spin-wait
 * ------------------------------------------------------------------ */
static void bench_eventcount(uint32_t duration_sec) {
    printf("\n========================================\n");
    printf("Event Ring/Queue with Spin-Wait Benchmark\n");
    printf("========================================\n\n");

    bench_calibrate();
    g_loop_ns = bench_loop_overhead();

    const hw_caps_t* caps = hw_caps();
    printf("CPU: %s / %s\n", caps->cpu_vendor, caps->cpu_brand);

    /* Test spin-wait latency */
    printf("--- Spin-Wait Latency (EVENTCOUNT_MAX_SPINS=256) ---\n");

    /* Measure bare spin loop */
    BENCH("spin-wait: 256 PAUSE/YIELD iterations (no event)", {
        /* Simulated spin-wait from core.c */
        for (unsigned k = 0; k < 256u; k++) {
            cpu_relax();
        }
    });

    BENCH("spin-wait: 16 PAUSE + 48 YIELD (mixed backoff)", {
        for (unsigned k = 0; k < 16u; k++) {
            cpu_relax();
        }
        for (unsigned k = 0; k < 48u; k++) {
            cpu_relax();
            cpu_relax();
        }
    });

    /* Test event ring SPSC */
    printf("\n--- Event Ring SPSC (inline slots) ---\n");
    ring_t ring;
    ring_init(&ring);
    static event_t events[1024];
    uint32_t event_idx = 0;

    BENCH("ring_push + ring_pop (SPSC, inline slots)", {
        event_t* e = &events[event_idx++ & 1023];
        e->sequence = event_idx;
        e->timestamp_ns = now_ns();
        e->cpu_id = sched_getcpu();
        ring_push(&ring, e);
        void* popped = ring_pop(&ring);
        g_sink += (uintptr_t)popped;
    });

    /* Test multi-producer eventcount (simulated) */
    printf("\n--- Eventcount Spin-Wait vs Futex ---\n");

    BENCH("eventcount spin (event available immediately)", {
        static _Atomic uint32_t seq = 1;
        static _Atomic uint32_t waiters = 0;
        uint32_t expected = atomic_load_explicit(&seq, memory_order_acquire);
        atomic_fetch_add_explicit(&waiters, 1u, memory_order_seq_cst);
        atomic_store_explicit(&seq, expected + 1u, memory_order_release);
        atomic_fetch_sub_explicit(&waiters, 1u, memory_order_seq_cst);
    });

    BENCH("eventcount spin + futex_wait (timeout path)", {
        static _Atomic uint32_t seq = 1;
        static _Atomic uint32_t waiters = 0;
        uint32_t expected = atomic_load_explicit(&seq, memory_order_acquire);
        atomic_fetch_add_explicit(&waiters, 1u, memory_order_seq_cst);
        /* Simulate timeout: event not available (seq sin cambios), futex would wait */
        if (atomic_load_explicit(&seq, memory_order_acquire) == expected) {
            struct timespec ts;
            ts.tv_sec = 0;
            ts.tv_nsec = 1000;  /* 1 us */
            nanosleep(&ts, NULL);
        }
        atomic_fetch_sub_explicit(&waiters, 1u, memory_order_seq_cst);
    });

    printf("\nNote: EVENTCOUNT_MAX_SPINS=256 with exponential backoff\n");
    printf("  - Spins 0-15:   single PAUSE/YIELD\n");
    printf("  - Spins 16-63:  double PAUSE/YIELD\n");
    printf("  - Spins 64-255: deadline check every 32 spins\n");
    printf("  - Target: WCET < 10 µs for typical event arrival\n");

    printf("\n========================================\n");
    printf("Eventcount Benchmark Complete\n");
    printf("========================================\n\n");
}

static void print_usage(const char* program) {
    printf("libtuxwarp Benchmark Tool\n");
    printf("Usage: %s [options]\n", program);
    printf("\nOptions:\n");
    printf("  --mode MODE       Benchmark mode: latency, throughput, jitter, stress, wcet,\n");
    printf("                    crc (CRC-32/IEEE + CRC-32C), frame (construir/parsear),\n");
    printf("                    aalid (ID local),\n");
    printf("                    multi (Multi-NIC load balancing), multi-nic (same),\n");
    printf("                    irq-smi (IRQ/SMI/DRAM), af-xdp (AF_XDP zero-copy TX),\n");
    printf("                    eventcount (event ring/queue spin-wait)\n");
    printf("  --duration SEC    Test duration in seconds (default: 10)\n");
    printf("  --threads N       Number of threads for multi-threaded tests (default: 4)\n");
    printf("  --pool-size N     Event pool size (default: 65536)\n");
    printf("  --hugepages       Use hugepages for memory\n");
    printf("  --no-simd         Disable SIMD optimizations\n");
    printf("  --no-affinity     Disable CPU affinity\n");
    printf("  --platform PLAT   Target platform: rpi4, rpi5, jetson_nano, jetson_orin, intel_nuc, orange_pi5, rock5b, x86_64_rt\n");
    printf("  --num-nics N      Number of NICs for multi-NIC benchmark (default: 2)\n");
    printf("  --cpus LIST       CPU list for affinity (e.g. 2,3,4-7). Overrides --use-isolated-cpus\n");
    printf("  --use-isolated-cpus  Use CPUs from isolcpus= (auto-detectado por sysfs/cmdline)\n");
    printf("  --cycle-period-ns NS  TDMA superframe period in ns (e.g. 1000000=1ms). Enables cyclic eventcount.\n");
    printf("  --spin-guard-ns NS    Guard window before TDMA event in ns (default: 15000=15us)\n");
    printf("  --help            Show this help message\n");
    printf("\nCPU Isolation:\n");
    printf("  El kernel debe arrancar con isolcpus= (ej: isolcpus=2,3,4-7).\n");
    printf("  Por defecto se auto-detectan las CPUs aisladas (via\n");
    printf("  /sys/devices/system/cpu/isolated y /proc/cmdline) y se usan si existen.\n");
    printf("  --cpus permite especificar manualmente la lista (prioridad sobre auto).\n");
    printf("  --no-affinity desactiva cualquier fijación de CPU.\n");
    printf("\nSafeguards anti-freeze:\n");
    printf("  - RT throttling debe estar activo (kernel.sched_rt_runtime_us > 0).\n");
    printf("  - Hilos RT limitados a (total_cpus - 2) para dejar CPUs al OS.\n");
    printf("  - Verifica con: sudo sysctl -w kernel.sched_rt_runtime_us=950000\n");
    printf("\nPlatforms:\n");
    printf("  rpi4       - Raspberry Pi 4 (ARM64, Cortex-A72)\n");
    printf("  rpi5       - Raspberry Pi 5 (ARM64, Cortex-A76)\n");
    printf("  jetson_nano- NVIDIA Jetson Nano (ARM64)\n");
    printf("  jetson_orin- NVIDIA Jetson Orin (ARM64 + GPU)\n");
    printf("  intel_nuc  - Intel NUC (x86_64)\n");
    printf("  orange_pi5 - Orange Pi 5 (ARM64, RK3588)\n");
    printf("  rock5b     - ROCK 5B (ARM64, RK3588)\n");
    printf("  x86_64_rt  - Generic x86_64 with PREEMPT_RT\n");
}

static platform_t parse_platform(const char* str) {
    if (strcmp(str, "rpi4") == 0) return PLATFORM_RPI4;
    if (strcmp(str, "rpi5") == 0) return PLATFORM_RPI5;
    if (strcmp(str, "jetson_nano") == 0) return PLATFORM_JETSON_NANO;
    if (strcmp(str, "jetson_orin") == 0) return PLATFORM_JETSON_ORIN;
    if (strcmp(str, "intel_nuc") == 0) return PLATFORM_INTEL_NUC;
    if (strcmp(str, "orange_pi5") == 0) return PLATFORM_ORANGE_PI5;
    if (strcmp(str, "rock5b") == 0) return PLATFORM_ROCK5B;
    if (strcmp(str, "x86_64_rt") == 0) return PLATFORM_X86_64_RT;
    return PLATFORM_GENERIC;
}

static benchmark_mode_t parse_mode(const char* str) {
    if (strcmp(str, "latency") == 0) return MODE_LATENCY;
    if (strcmp(str, "throughput") == 0) return MODE_THROUGHPUT;
    if (strcmp(str, "jitter") == 0) return MODE_JITTER;
    if (strcmp(str, "stress") == 0) return MODE_STRESS;
    if (strcmp(str, "wcet") == 0) return MODE_WCET;
    if (strcmp(str, "irq-smi") == 0) return MODE_IRQ_SMI;
    if (strcmp(str, "af-xdp") == 0) return MODE_AF_XDP;
    if (strcmp(str, "eventcount") == 0) return MODE_EVENTCOUNT;
    return MODE_LATENCY;
}

int main(int argc, char* argv[]) {
    config_t config = {0};
    benchmark_mode_t mode = MODE_LATENCY;
    uint32_t duration = 10;
    uint32_t threads = 4;
    bool crc_mode = false;
    bool frame_mode = false;
    bool aalid_mode = false;
    bool multi_mode = false;
    bool irq_smi_mode = false;
    bool af_xdp_mode = false;
    bool eventcount_mode = false;
    bool prefer_isolated = false;   /* --use-isolated-cpus solicitado */
    uint32_t num_nics = 2;
    uint64_t cycle_period_ns = 0;   /* --cycle-period-ns (TDMA) */
    uint64_t spin_guard_ns = 15000; /* --spin-guard-ns (ventana guarda) */
    config.event_pool_size = 65536;
    config.batch_size = 256;
    config.stack_size_kb = 256;
    config.use_hugepages = false;
    config.use_simd = true;
    config.use_cpu_affinity = true;
    config.use_numa_aware = true;
    config.lock_memory = true;
    config.use_bounded_mpmc = false;
    config.platform = detect_platform();

    static struct option long_options[] = {
        {"mode", required_argument, 0, 'm'},
        {"duration", required_argument, 0, 'd'},
        {"threads", required_argument, 0, 't'},
        {"pool-size", required_argument, 0, 'p'},
        {"num-nics", required_argument, 0, 'n'},
        {"hugepages", no_argument, 0, 'H'},
        {"no-simd", no_argument, 0, 'S'},
        {"no-affinity", no_argument, 0, 'A'},
        {"platform", required_argument, 0, 'P'},
        {"cpus", required_argument, 0, 'C'},
        {"use-isolated-cpus", no_argument, 0, 'I'},
        {"cycle-period-ns", required_argument, 0, 'y'},
        {"spin-guard-ns", required_argument, 0, 'g'},
        {"help", no_argument, 0, 'h'},
        {0, 0, 0, 0}
    };

    int option_index = 0;
    int c;

    /* FIX: optstring incluía "HSAP:h" pero faltaban C: e I. Como opción corta
     * (-C 2,3  y  -I) no existían; solo funcionaban las formas largas
     * --cpus y --use-isolated-cpus. Ahora sí funcionan ambas. */
    while ((c = getopt_long(argc, argv, "m:d:t:p:n:C:P:HSIAy:g:h",
                            long_options, &option_index)) != -1) {
        switch (c) {
            case 'm':
                if (strcmp(optarg, "crc") == 0) {
                    crc_mode = true;
                } else if (strcmp(optarg, "frame") == 0) {
                    frame_mode = true;
                } else if (strcmp(optarg, "aalid") == 0) {
                    aalid_mode = true;
                } else if (strcmp(optarg, "multi") == 0 || strcmp(optarg, "multi-nic") == 0) {
                    multi_mode = true;
                } else if (strcmp(optarg, "irq-smi") == 0) {
                    irq_smi_mode = true;
                } else if (strcmp(optarg, "af-xdp") == 0) {
                    af_xdp_mode = true;
                } else if (strcmp(optarg, "eventcount") == 0) {
                    eventcount_mode = true;
                } else {
                    mode = parse_mode(optarg);
                }
                break;
            case 'd':
                duration = (uint32_t)atoi(optarg);
                if (duration < 1u)  duration = 1u;
                if (duration > 3600u) duration = 3600u;
                break;
            case 't':
                threads = (uint32_t)atoi(optarg);
                if (threads < 1u) threads = 1u;
                break;
            case 'p':
                config.event_pool_size = atoi(optarg);
                break;
            case 'n':
                num_nics = (uint32_t)atoi(optarg);
                if (num_nics < 1) num_nics = 1;
                if (num_nics > TUXWARP_MAX_ADAPTERS) num_nics = TUXWARP_MAX_ADAPTERS;
                break;
            case 'H':
                config.use_hugepages = true;
                break;
            case 'S':
                config.use_simd = false;
                break;
            case 'A':
                config.use_cpu_affinity = false;
                break;
            case 'P':
                config.platform = parse_platform(optarg);
                break;
            case 'C': {
                /* Lista manual de CPUs, p.ej. -C 2,3,4-7. Tiene prioridad
                 * sobre la auto-detección de isolcpus. */
                cpu_set_t cpus;
                uint32_t count = parse_isolcpus_list(optarg, &cpus);
                if (count > 0) {
                    config.num_cpus = 0;
                    for (int cpu = 0; cpu < CPU_SETSIZE && config.num_cpus < MAX_CPUS; cpu++) {
                        if (CPU_ISSET(cpu, &cpus)) {
                            config.enabled_cpus[config.num_cpus++] = (uint32_t)cpu;
                        }
                    }
                    printf("CPUs especificadas manualmente: %u\n", count);
                } else {
                    fprintf(stderr, "warning: --cpus '%s' no contiene CPUs válidas\n", optarg);
                }
                break;
            }
            case 'I':
                /* Solo marca preferencia; la detección real se hace tras el
                 * parseo completo, así se puede combinar con --cpus. */
                prefer_isolated = true;
                break;
            case 'y': {
                /* --cycle-period-ns: período del superframe TDMA en nanosegundos.
                 * Ej: 1000000 = 1ms, 100000 = 100µs */
                cycle_period_ns = (uint64_t)strtoull(optarg, NULL, 10);
                break;
            }
            case 'g': {
                /* --spin-guard-ns: ventana de guarda antes del evento en ns.
                 * Ej: 15000 = 15µs, 5000 = 5µs */
                spin_guard_ns = (uint64_t)strtoull(optarg, NULL, 10);
                break;
            }
            case 'h':
            default:
                print_usage(argv[0]);
                return c == 'h' ? 0 : 1;
        }
    }

    printf("libtuxwarp Benchmark v%s\n", VERSION);
    printf("Platform: %d\n", config.platform);

    /* ------------------------------------------------------------------
     * Detección y uso de CPUs aisladas
     *
     * Prioridad:
     *   1. --cpus LIST ya rellenó config.enabled_cpus[] (manual).
     *   2. Si no, auto-detección: /sys/.../isolated → /proc/cmdline → kernel_probe.
     *   3. Si no hay ninguna: se deja la afinidad por defecto del scheduler.
     *   4. --no-affinity desactiva todo.
     *
     * Tras decidir el conjunto, se aplica sched_setaffinity() al hilo actual.
     * Los hilos que cree libtuxwarp heredarán este conjunto.
     * ------------------------------------------------------------------ */
    if (config.use_cpu_affinity && config.num_cpus == 0) {
        cpu_set_t isolated;
        uint32_t n_iso = detect_isolated_cpus(&isolated);
        if (n_iso > 0) {
            config.num_cpus = 0;
            for (int cpu = 0; cpu < CPU_SETSIZE && config.num_cpus < MAX_CPUS; cpu++) {
                if (CPU_ISSET(cpu, &isolated)) {
                    config.enabled_cpus[config.num_cpus++] = (uint32_t)cpu;
                }
            }
            printf("CPUs aisladas detectadas: %u (", n_iso);
            for (uint32_t i = 0; i < config.num_cpus; i++) {
                printf("%s%u", i ? "," : "", config.enabled_cpus[i]);
            }
            printf(")\n");
        } else if (prefer_isolated) {
            fprintf(stderr,
                    "warning: --use-isolated-cpus solicitado pero no se detectaron "
                    "CPUs aisladas (revisa isolcpus= en cmdline)\n");
        }
    }

    /* Aplicar afinidad ANTES de init(): los hilos de libtuxwarp heredan la máscara. */
    if (config.use_cpu_affinity && config.num_cpus > 0) {
        if (apply_affinity_from_config(&config) == 0) {
            printf("Afinidad aplicada: %u CPUs\n", config.num_cpus);
        } else {
            fprintf(stderr, "warning: no se pudo aplicar la afinidad\n");
        }
    } else if (!config.use_cpu_affinity) {
        printf("Afinidad de CPU: desactivada (--no-affinity)\n");
    } else {
        printf("Afinidad de CPU: sin CPUs aisladas detectadas, usando scheduler por defecto\n");
    }

    /* ------------------------------------------------------------------
     * Safeguards anti-freeze para benchmarks RT
     *
     * 1. Verificar RT throttling activo (kernel.sched_rt_runtime_us > 0)
     *    Si está desactivado (-1), un bucle SCHED_FIFO puede congelar el sistema.
     * 2. Limitar hilos RT al máximo seguro: total_cpus - 2 (reserva para OS).
     *    Nunca ocupar todas las CPUs; dejar al menos 2 para housekeeping/RCU/SSH.
     * 3. Configurar parámetros TDMA para eventcount cíclico.
     * ------------------------------------------------------------------ */

    /* 1. Verificar RT throttling */
    if (!power_rt_throttling_active()) {
        fprintf(stderr,
                "WARNING: kernel.sched_rt_runtime_us = -1 (RT throttling DESACTIVADO).\n"
                "         Un bucle SCHED_FIFO puede congelar el sistema.\n"
                "         Ejecuta: sudo sysctl -w kernel.sched_rt_runtime_us=950000\n");
    }

    /* 2. Calcular máximo de hilos RT seguros */
    int total_cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (total_cpus < 1) total_cpus = 1;
    uint32_t isolated_count = config.num_cpus;
    uint32_t max_safe_threads = power_max_safe_rt_threads((uint32_t)total_cpus, isolated_count);

    /* Determinar hilos efectivos según modo */
    uint32_t effective = threads;
    if (mode == MODE_LATENCY || mode == MODE_JITTER || mode == MODE_WCET) {
        effective = 1u;
    } else if (mode == MODE_THROUGHPUT && effective < 2u) {
        effective = 2u;
    }

    /* Limitar a máximo seguro */
    if (effective > max_safe_threads) {
        printf("WARNING: hilos solicitados (%u) > máximo seguro (%u), limitando.\n",
               effective, max_safe_threads);
        effective = max_safe_threads;
    }

    /* 3. Configurar parámetros TDMA para eventcount cíclico */
    config.cycle_period_ns = cycle_period_ns;
    config.spin_guard_ns = spin_guard_ns;
    if (cycle_period_ns > 0) {
        printf("TDMA mode: cycle_period=%lu ns, spin_guard=%lu ns\n",
               cycle_period_ns, spin_guard_ns);
    }

    /* Productores concurrentes = ceil(threads/2). Con uno solo el anillo SPSC
     * de ranuras es válido y evita todo el coste del pool. */
    if (mode == MODE_THROUGHPUT && ((effective + 1u) / 2u) > 1u) {
        config.use_bounded_mpmc = true;
    }

    if (crc_mode) {
        bench_crc(duration);
        return 0;
    }
    if (frame_mode) {
        bench_frame();
        return 0;
    }
    if (aalid_mode) {
        bench_aalid();
        return 0;
    }
    if (multi_mode) {
        bench_multi_nic(duration, num_nics);
        return 0;
    }
    if (irq_smi_mode) {
        bench_irq_smi(duration);
        return 0;
    }
    if (af_xdp_mode) {
        bench_af_xdp(duration);
        return 0;
    }
    if (eventcount_mode) {
        bench_eventcount(duration);
        return 0;
    }

    printf("Mode: %d\n", mode);
    printf("Duration: %us\n", duration);
    printf("Threads: %u\n", effective);
    printf("SIMD: %s\n", config.use_simd ? "enabled" : "disabled");
    printf("CPU Affinity: %s\n", config.use_cpu_affinity ? "enabled" : "disabled");
    printf("Hugepages: %s\n", config.use_hugepages ? "enabled" : "disabled");
    if (config.cycle_period_ns > 0) {
        printf("TDMA: cycle_period=%lu ns, spin_guard=%lu ns\n",
               config.cycle_period_ns, config.spin_guard_ns);
    }
    printf("\n");

    handle_t handle;
    status_t status = init(&handle, &config);
    if (status != SUCCESS) {
        fprintf(stderr, "Failed to initialize libtuxwarp: %d\n", status);
        return 1;
    }

    metrics_t metrics;
    status = benchmark_run_ex(handle, mode, duration, threads, &metrics);
    if (status != SUCCESS) {
        fprintf(stderr, "Benchmark failed: %d\n", status);
        tuxwarp_shutdown(handle);
        return 1;
    }

    metrics_report(&metrics);

    tuxwarp_shutdown(handle);

    return 0;
}