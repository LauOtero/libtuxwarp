/*
 * test_discover.c — Pruebas del descubrimiento de topología (solo lectura).
 *
 * Verifica el comportamiento seguro ante entradas degeneradas y los invariantes
 * de la recomendación de CPUs: valores distintos, acotados por `cap` y menores
 * que el número de CPUs en línea. `cgroup_writable` implica `cgroup_v2`.
 */
#define _POSIX_C_SOURCE 200809L

#include "discover.h"
#include "tuxrtd/tuxrtd_proto.h" /* TUXRTD_MAX_CPUS */

#include <stdint.h>
#include <stdio.h>

static int g_fails = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            (void)fprintf(stderr, "FALLO %s:%d: %s\n", __FILE__, __LINE__, \
                          #cond);                                        \
            g_fails++;                                                   \
        }                                                                \
    } while (0)

int main(void)
{
    /* --- CPUs en línea: al menos 1 en cualquier sistema soportado --- */
    uint32_t online = tuxrtd_discover_online_cpus();
    CHECK(online >= 1u);

    uint32_t out[TUXRTD_MAX_CPUS];

    /* --- Entradas degeneradas: devuelven 0 y no escriben fuera de rango --- */
    CHECK(tuxrtd_discover_isolated_cpus(NULL, 4u) == 0u);
    CHECK(tuxrtd_discover_isolated_cpus(out, 0u) == 0u);
    CHECK(tuxrtd_discover_recommend(NULL, 4u) == 0u);
    CHECK(tuxrtd_discover_recommend(out, 0u) == 0u);

    /* --- Recommend con cap 1: como mucho 1 CPU --- */
    uint32_t n1 = tuxrtd_discover_recommend(out, 1u);
    CHECK(n1 <= 1u);

    /* --- Recommend completo: invariantes --- */
    uint32_t n = tuxrtd_discover_recommend(out, (uint32_t)TUXRTD_MAX_CPUS);
    CHECK(n <= (uint32_t)TUXRTD_MAX_CPUS);
    for (uint32_t i = 0u; i < n; i++) {
        /* Las CPUs sugeridas deben existir en el sistema. */
        CHECK(out[i] < online);
        for (uint32_t j = i + 1u; j < n; j++) {
            if (out[i] == out[j]) {
                CHECK(0);
            }
        }
    }

    /* --- Capacidades de cgroup: booleanas y coherentes --- */
    int v2 = tuxrtd_discover_cgroup_v2();
    int wr = tuxrtd_discover_cgroup_writable();
    CHECK(v2 == 0 || v2 == 1);
    CHECK(wr == 0 || wr == 1);
    if (wr) {
        CHECK(v2 == 1); /* no se puede escribir si no es cgroup v2 */
    }

    if (g_fails == 0) {
        (void)printf("test_discover: OK\n");
    }
    return (g_fails == 0) ? 0 : 1;
}
