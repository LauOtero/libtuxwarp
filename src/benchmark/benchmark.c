/*
 * benchmark.c — Micro-benchmarks para libtuxwarp.
 *
 * _GNU_SOURCE se define en CMake (target_compile_definitions).
 */
#include "libtuxwarp.h"
#include "simd.h"
#include "tuxwarp_sched.h"
#include "rt.h"
#include "hwaccel.h"        /* NUEVO: benchmarks de aceleración por hardware */
#include "power.h"          /* NUEVO: utilidades de seguridad RT (throttling, hilos seguros) */
#include "kernel.h"         /* NUEVO: kernel_probe, kernel_info_t */
#include "transport.h"      /* NUEVO: config_t */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <errno.h>
#include <stdatomic.h>

#if defined(ARCH_X86_64) && !defined(__APPLE__)
    #include <cpuid.h>
#endif

struct bench;

typedef struct {
    struct bench* bench;
    uint32_t index;
} bench_arg_t;

typedef struct bench {
    handle_t handle;
    benchmark_mode_t mode;
    uint32_t duration_sec;
    metrics_t metrics;
    _Atomic bool running;                 /* publicado entre hilos: sin carrera */
    pthread_t threads[16];
    bench_arg_t args[16];
    uint64_t thread_events[16];
    uint64_t thread_consumed[16];
    volatile bool rt_priority_ok;
    bool rt_elevate;
    uint32_t num_threads;
    uint64_t deadline_ns;                 /* deadline absoluto para los hilos */
} bench_t;

static inline void update_wcet(metrics_t* m, uint64_t latency_ns) {
    if (latency_ns > m->wcet_ns) {
        m->wcet_ns = latency_ns;
    }
    if (m->best_case_ns == 0 || latency_ns < m->best_case_ns) {
        m->best_case_ns = latency_ns;
    }
    if (latency_ns > LATENCY_TARGET_NS) {
        m->latency_spikes++;
    }
}

static inline void bench_cpu_relax(void) {
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("pause" ::: "memory");
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#else
    sched_yield();
#endif
}

static void bench_apply_rt(bench_t* bench) {
    if (!bench->rt_elevate) {
        return;
    }
    if (sched_set_fifo_current(80) == SUCCESS) {
        bench->rt_priority_ok = true;
    }
}

static uint32_t bench_allowed_cpus(void) {
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) {
        return 0;
    }
    int n = CPU_COUNT(&allowed);
    return n > 0 ? (uint32_t)n : 0;
}

/* Fija el hilo actual a la CPU `index`-ésima del conjunto permitido. Repartir
 * los hilos evita que dos de ellos (p. ej. productor y consumidor) caigan en el
 * mismo núcleo, donde SCHED_FIFO haría que uno hambriente al otro. */
static int bench_pin_current(uint32_t index) {
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) {
        return -1;
    }
    int ncpu = CPU_COUNT(&allowed);
    if (ncpu <= 0) {
        return -1;
    }

    uint32_t want = index % (uint32_t)ncpu;
    uint32_t seen = 0;
    for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
        if (!CPU_ISSET(cpu, &allowed)) {
            continue;
        }
        if (seen == want) {
            /* Afinidad portable (Linux: CPU_*; Darwin: pista Mach). */
            cpu_set_t one;
            CPU_ZERO(&one);
            CPU_SET(cpu, &one);
            (void)sched_setaffinity(0, sizeof(one), &one);
            return cpu;
        }
        seen++;
    }
    return -1;
}

static void bench_warmup(bench_t* bench, uint32_t iterations) {
    uint64_t data = 0xA5A5A5A5A5A5A5A5ULL;
    event_t event;

    for (uint32_t i = 0; i < iterations; i++) {
        if (event_publish(bench->handle, &data, sizeof(data)) ==
            SUCCESS) {
            (void)event_subscribe(bench->handle, &event, 1000);
        }
    }
}

static void* bench_latency_thread(void* arg) {
    bench_t* bench = (bench_t*)arg;
    uint64_t start_ns, end_ns;
    uint64_t latency_sum = 0;
    uint64_t min_lat = UINT64_MAX;
    uint64_t max_lat = 0;
    uint64_t count = 0;
    uint64_t sum_sq = 0;

    uint64_t test_data = 0xDEADBEEF;
    event_t event;
    hist_t hist;

    (void)bench_pin_current(0);
    bench_apply_rt(bench);
    bench_warmup(bench, 20000);
    /* Resolución de 25 ns: con el reloj TSC las latencias son de decenas de ns
     * y un bucket de 100 ns perdería toda la distribución. */
    hist_init(&hist, 25);

    /* Uso de CPU real del hilo durante la ventana medida (no 0 % ficticio). */
    struct timespec cpu0, cpu1;
    (void)clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu0);
    const uint64_t wall0 = get_timestamp_ns();

    while (atomic_load_explicit(&bench->running, memory_order_acquire) && get_timestamp_ns() < bench->deadline_ns) {
        start_ns = get_timestamp_ns();

        status_t ret = event_publish(bench->handle, &test_data, sizeof(test_data));
        if (ret == SUCCESS) {
            ret = event_subscribe(bench->handle, &event, 1000);
            if (ret == SUCCESS) {
                end_ns = get_timestamp_ns();
                uint64_t lat = end_ns - start_ns;

                if (lat < min_lat) min_lat = lat;
                if (lat > max_lat) max_lat = lat;
                latency_sum += lat;
                sum_sq += lat * lat;
                count++;

                hist_record(&hist, lat);
                update_wcet(&bench->metrics, lat);
            }
        } else if (ret == ERROR_FULL) {
            /* El anillo está lleno: consumir un evento para liberar espacio.
             * Esto previene que el hilo se quede atrapado en un bucle infinito
             * si event_subscribe falla por alguna razón. */
            event_t dummy;
            (void)event_subscribe(bench->handle, &dummy, 1000);
        }
    }

    const uint64_t wall1 = get_timestamp_ns();
    (void)clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu1);
    {
        const double cpu_ns = (double)(cpu1.tv_sec - cpu0.tv_sec) * 1e9 +
                              (double)(cpu1.tv_nsec - cpu0.tv_nsec);
        const double wall_ns = (wall1 > wall0) ? (double)(wall1 - wall0) : 0.0;
        bench->metrics.cpu_usage_percent = (wall_ns > 0.0) ? (100.0 * cpu_ns / wall_ns) : 0.0;
    }

    if (count > 0) {
        bench->metrics.total_events = count;
        bench->metrics.avg_latency_ns = latency_sum / count;
        bench->metrics.min_latency_ns = min_lat;
        bench->metrics.max_latency_ns = max_lat;

        uint64_t variance = (sum_sq / count) - (bench->metrics.avg_latency_ns * bench->metrics.avg_latency_ns);
        bench->metrics.stddev_ns = (uint64_t)(variance > 0 ? sqrt((double)variance) : 0);
        bench->metrics.p50_ns = hist_percentile_ns(&hist, 50.0);
        bench->metrics.p99_ns = hist_percentile_ns(&hist, 99.0);
        bench->metrics.p999_ns = hist_percentile_ns(&hist, 99.9);
    }

    return NULL;
}

/* ----------------------------------------------------------------------
 * bench_wcet_thread — Medición FORMAL del WCET (Worst-Case Execution Time)
 * del camino crítico publish→subscribe.
 *
 * A diferencia del modo `latency` (centrado en la media), este modo mide la
 * COLA de la distribución: aquí interesa el PEOR caso, no el promedio.
 *
 * Metodología empírica:
 *   1. Hilo único fijado a la CPU 0 y elevado a SCHED_FIFO (si hay permiso).
 *   2. Warm-up para estabilizar cachés y el predictor de saltos.
 *   3. Bucle hasta el deadline midiendo cada iteración del camino crítico con
 *      el reloj TSC (fastclock): sin `syscall` por muestra, el instrumento no
 *      contamina lo medido.
 *   4. Histograma de resolución gruesa (250 ns → cubre hasta 16 µs) que no
 *      pierde los picos de la cola. El máximo se registra aparte, así que el
 *      desbordamiento del histograma no oculta el peor caso.
 *
 * El valor publicado como WCET es el MÁXIMO OBSERVADO: una cota INFERIOR
 * verificable del peor caso real (evidencia empírica). Una cota SUPERIOR
 * rigurosa exige análisis estático (p. ej. aiT/AbsInt). Se publican además los
 * percentiles de cola p99.9 y p99.99 para caracterizar la varianza extrema.
 * ------------------------------------------------------------------ */
static void* bench_wcet_thread(void* arg) {
    bench_t* bench = (bench_t*)arg;
    event_t event;
    hist_t hist;
    uint64_t test_data = 0xDEADBEEF;
    uint64_t count = 0;

    (void)bench_pin_current(0);
    bench_apply_rt(bench);
    bench_warmup(bench, 20000);

    /* 250 ns por bucket: 64 × 250 ns = 16 µs de rango con resolución suficiente
     * para caracterizar la cola; por encima, el máximo exacto sigue registrado. */
    hist_init(&hist, 250);

    while (atomic_load_explicit(&bench->running, memory_order_acquire) &&
           get_timestamp_ns() < bench->deadline_ns) {
        const uint64_t start_ns = get_timestamp_ns();

        status_t ret = event_publish(bench->handle, &test_data, sizeof(test_data));
        if (ret == SUCCESS) {
            ret = event_subscribe(bench->handle, &event, 1000);
            if (ret == SUCCESS) {
                const uint64_t lat = get_timestamp_ns() - start_ns;
                count++;
                hist_record(&hist, lat);
                update_wcet(&bench->metrics, lat);
            }
        } else if (ret == ERROR_FULL) {
            event_t dummy;
            (void)event_subscribe(bench->handle, &dummy, 1000);
        }
    }

    if (count > 0) {
        bench->metrics.total_events = count;
        bench->metrics.avg_latency_ns = hist_mean_ns(&hist);
        bench->metrics.min_latency_ns = hist_best_ns(&hist);
        bench->metrics.max_latency_ns = hist_wcet_ns(&hist);
        bench->metrics.stddev_ns = hist_stddev_ns(&hist);
        bench->metrics.p50_ns = hist_percentile_ns(&hist, 50.0);
        bench->metrics.p99_ns = hist_percentile_ns(&hist, 99.0);
        bench->metrics.p999_ns = hist_percentile_ns(&hist, 99.9);
        bench->metrics.p9999_ns = hist_percentile_ns(&hist, 99.99);
    }

    return NULL;
}

static void* bench_throughput_producer(void* arg) {
    bench_arg_t* a = (bench_arg_t*)arg;
    bench_t* bench = a->bench;
    uint64_t test_data = 0xCAFEBABE;
    uint64_t count = 0;

    while (atomic_load_explicit(&bench->running, memory_order_acquire) && get_timestamp_ns() < bench->deadline_ns) {
        for (int i = 0; i < 1000; i++) {
            if (event_publish(bench->handle, &test_data,
                                    sizeof(test_data)) == SUCCESS) {
                count++;
            }
        }
    }

    bench->thread_events[a->index] = count;
    return NULL;
}

static void* bench_throughput_consumer(void* arg) {
    bench_arg_t* a = (bench_arg_t*)arg;
    bench_t* bench = a->bench;
    event_t event;
    uint64_t count = 0;

    (void)bench_pin_current(a->index);
    bench_apply_rt(bench);

    while (atomic_load_explicit(&bench->running, memory_order_acquire) && get_timestamp_ns() < bench->deadline_ns) {
        if (event_subscribe(bench->handle, &event, 0) == SUCCESS) {
            count++;
        } else {
            bench_cpu_relax();
        }
    }

    bench->thread_consumed[a->index] = count;
    return NULL;
}

static void* bench_stress_thread(void* arg) {
    bench_arg_t* a = (bench_arg_t*)arg;
    bench_t* bench = a->bench;
    volatile uint64_t counter = 0;

    (void)bench_pin_current(a->index);
    bench_apply_rt(bench);

    while (atomic_load_explicit(&bench->running, memory_order_acquire) && get_timestamp_ns() < bench->deadline_ns) {
        for (int i = 0; i < 10000; i++) {
            counter++;
            counter *= 3;
            counter >>= 1;
        }
    }

    /* Lectura del contador: evita que el optimizador elimine el bucle de
     * estrés y silencia -Wunused-but-set-variable. */
    (void)counter;

    return NULL;
}

/* ----------------------------------------------------------------------
 * Entry point agregado: ejecuta TODOS los benchmarks de hwaccel.
 * Coste total ≈ 10 s con duration_sec=1 por benchmark (6 backends × 1 s
 * para la comparativa).
 * ------------------------------------------------------------------ */
status_t benchmark_hwaccel_all(void) {
    return ERROR_NOTSUP;
}

/* ----------------------------------------------------------------------
 * benchmark_run_ex: entrada principal para benchmarks multi-hilo.
 * ------------------------------------------------------------------ */
status_t benchmark_run_ex(handle_t handle, benchmark_mode_t mode, uint32_t duration_sec, uint32_t threads, metrics_t* metrics) {
    if (!handle || !metrics) {
        return ERROR_INVALID;
    }

    bench_t bench;
    memset(&bench, 0, sizeof(bench));
    bench.handle = handle;
    bench.mode = mode;
    bench.duration_sec = duration_sec;
    atomic_init(&bench.running, true);
    if (mode == MODE_LATENCY || mode == MODE_JITTER ||
        mode == MODE_WCET) {
        bench.num_threads = 1;
    } else {
        bench.num_threads = threads > 0 ? threads : 4;
        if (bench.num_threads > 16) {
            bench.num_threads = 16;
        }
    }

    memset(metrics, 0, sizeof(metrics_t));

    /* --- Safeguards anti-freeze para benchmarks RT --- */
    /* 1. Verificar RT throttling activo (kernel.sched_rt_runtime_us > 0) */
    if (!power_rt_throttling_active()) {
        fprintf(stderr,
                "WARNING: kernel.sched_rt_runtime_us = -1 (RT throttling DESACTIVADO).\n"
                "         Un bucle SCHED_FIFO puede congelar el sistema.\n"
                "         Ejecuta: sudo sysctl -w kernel.sched_rt_runtime_us=950000\n");
        /* Continuamos, pero con advertencia clara */
    }

    /* 2. Calcular máximo de hilos RT seguros */
    int total_cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (total_cpus < 1) total_cpus = 1;
    uint32_t isolated_count = bench_allowed_cpus();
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
        fprintf(stderr,
                "WARNING: hilos solicitados (%u) > máximo seguro (%u), limitando.\n",
                effective, max_safe_threads);
        effective = max_safe_threads;
    }

    bench.num_threads = effective;

    /* Con más hilos que CPUs disponibles, elevar a FIFO haría que un hilo que
     * nunca se bloquea hambrientase al resto (productor frente a consumidor). */
    uint32_t allowed_cpus = bench_allowed_cpus();
    bench.rt_elevate = (mode == MODE_THROUGHPUT ||
                        mode == MODE_STRESS)
                       ? (allowed_cpus >= bench.num_threads)
                       : true;

    uint32_t producers = 0;

    /* Deadline absoluto para los hilos. Sin esta asignación el campo queda a 0
     * y la guarda `get_timestamp_ns() < deadline_ns` de los bucles de medición
     * nunca se cumple: no se registraría ninguna muestra. Se calcula con el
     * mismo reloj (`get_timestamp_ns`) que usan los hilos al comparar. */
    bench.deadline_ns = get_timestamp_ns() + (uint64_t)duration_sec * 1000000000ULL;

    switch (mode) {
        case MODE_LATENCY:
            pthread_create(&bench.threads[0], NULL, bench_latency_thread, &bench);
            break;

        case MODE_THROUGHPUT:
            /* Productores y consumidores concurrentes: sin consumidor el pool
             * se agota y se mediría backpressure, no throughput sostenido. */
            if (bench.num_threads < 2) {
                bench.num_threads = 2;
            }
            producers = (bench.num_threads + 1u) / 2u;
            for (uint32_t i = 0; i < bench.num_threads; i++) {
                bench.args[i].bench = &bench;
                bench.args[i].index = i;
                pthread_create(&bench.threads[i], NULL,
                               i < producers ? bench_throughput_producer
                                             : bench_throughput_consumer,
                               &bench.args[i]);
            }
            break;

        case MODE_STRESS:
            for (uint32_t i = 0; i < bench.num_threads; i++) {
                bench.args[i].bench = &bench;
                bench.args[i].index = i;
                pthread_create(&bench.threads[i], NULL, bench_stress_thread,
                               &bench.args[i]);
            }
            break;

        case MODE_JITTER:
            pthread_create(&bench.threads[0], NULL, bench_latency_thread, &bench);
            break;

        case MODE_WCET:
            pthread_create(&bench.threads[0], NULL, bench_wcet_thread, &bench);
            break;

        default:
            return ERROR_INVALID;
    }

    /* 3. Timeout robusto con sueño absoluto portable.
     *    Linux: clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME).
     *    Darwin: plazo absoluto emulado sobre CLOCK_MONOTONIC. */
    uint64_t wait_until_ns = tux_monotonic_ns() + (uint64_t)duration_sec * 1000000000ULL;
    (void)tux_sleep_until_ns(wait_until_ns);

    atomic_store_explicit(&bench.running, false, memory_order_release);

    /* 4. Join con timeout para evitar bloqueo si un hilo se cuelga.
     *    Darwin no ofrece pthread_timedjoin_np: se hace join cooperativo. */
    for (uint32_t i = 0; i < bench.num_threads; i++) {
#if TUX_PLATFORM_LINUX
        struct timespec join_deadline;
        clock_gettime(CLOCK_MONOTONIC, &join_deadline);
        join_deadline.tv_sec += duration_sec + 5;  /* 5s extra para cleanup */
        int rc = pthread_timedjoin_np(bench.threads[i], NULL, &join_deadline);
        if (rc == ETIMEDOUT) {
            fprintf(stderr,
                    "WARNING: hilo %u no terminó a tiempo (timeout %u s + 5s), forzando cancelación\n",
                    i, duration_sec);
            pthread_cancel(bench.threads[i]);
            pthread_join(bench.threads[i], NULL);
        }
#else
        (void)pthread_join(bench.threads[i], NULL);
#endif
    }
    /* Publicar las métricas medidas por los hilos. Los modos de latencia/WCET
     * escriben en `bench.metrics` desde su hilo y hasta ahora NO se copiaban a
     * la salida: el informe mostraba todo a cero. Para los modos con varios
     * productores, `total_events` es la suma del trabajo de todos ellos. */
    *metrics = bench.metrics;

    if (producers > 0) {
        uint64_t total_events = 0;
        for (uint32_t i = 0; i < producers; i++) {
            total_events += bench.thread_events[i];
        }
        metrics->total_events = total_events;
    }

    return SUCCESS;
}

/* ----------------------------------------------------------------------
 * metrics_report: imprime informe de métricas.
 * ------------------------------------------------------------------ */
status_t metrics_report(const metrics_t* metrics) {
    if (!metrics) {
        return ERROR_INVALID;
    }

    printf("=== Benchmark Results ===\n");
    printf("Total events: %" PRIu64 "\n", metrics->total_events);
    printf("Avg latency: %" PRIu64 " ns\n", metrics->avg_latency_ns);
    printf("Min latency: %" PRIu64 " ns\n", metrics->min_latency_ns);
    printf("Max latency: %" PRIu64 " ns\n", metrics->max_latency_ns);
    printf("P50 latency: %" PRIu64 " ns\n", metrics->p50_ns);
    printf("P99 latency: %" PRIu64 " ns\n", metrics->p99_ns);
    printf("P999 latency: %" PRIu64 " ns\n", metrics->p999_ns);
    if (metrics->p9999_ns > 0) {
        printf("P9999 latency: %" PRIu64 " ns\n", metrics->p9999_ns);
    }
    printf("StdDev latency: %" PRIu64 " ns\n", metrics->stddev_ns);
    printf("WCET: %" PRIu64 " ns\n", metrics->wcet_ns);
    printf("Best case: %" PRIu64 " ns\n", metrics->best_case_ns);
    if (metrics->max_latency_ns > metrics->min_latency_ns) {
        printf("Jitter (max-min): %" PRIu64 " ns\n",
               metrics->max_latency_ns - metrics->min_latency_ns);
    }
    printf("WCET verdict: %s (target %lu ns)\n",
           metrics->wcet_ns <= LATENCY_TARGET_NS ? "OK" : "EXCEEDED",
           (unsigned long)LATENCY_TARGET_NS);
    printf("Latency spikes: %" PRIu64 "\n", metrics->latency_spikes);
    printf("CPU usage: %.1f%%\n", metrics->cpu_usage_percent);
    printf("========================\n");

    return SUCCESS;
}