/*
 * test_registry.c — Pruebas del registro de leases y de la agregación de estado.
 *
 * Cubre: alta/baja de leases, búsqueda, contador de activos, perfil dominante
 * (con la prioridad documentada LOW_LATENCY > THROUGHPUT), unión de CPUs sin
 * duplicados y saturación de la tabla (sin desbordar).
 */
#define _POSIX_C_SOURCE 200809L

#include "registry.h"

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
    tuxrtd_registry_t r;
    tuxrtd_registry_init(&r);
    CHECK(tuxrtd_registry_active(&r) == 0u);
    CHECK(tuxrtd_registry_dominant_profile(&r) == (uint32_t)TUXRTD_PROFILE_NONE);
    CHECK(tuxrtd_registry_find(&r, 10) == NULL);
    CHECK(tuxrtd_registry_remove(&r, 10) == 0);

    /* --- Alta de un lease con CPUs explícitas --- */
    const uint32_t cpus_a[3] = { 4u, 5u, 6u };
    uint32_t s1 = tuxrtd_registry_add(&r, 10, 1000,
                                      (uint32_t)TUXRTD_PROFILE_THROUGHPUT,
                                      cpus_a, 3u);
    CHECK(s1 != 0u);
    CHECK(tuxrtd_registry_active(&r) == 1u);

    tuxrtd_lease_t* l = tuxrtd_registry_find(&r, 10);
    CHECK(l != NULL);
    if (l != NULL) {
        CHECK(l->fd == 10);
        CHECK(l->pid == 1000);
        CHECK(l->session == s1);
        CHECK(l->profile == (uint32_t)TUXRTD_PROFILE_THROUGHPUT);
        CHECK(l->n_cpus == 3u);
        CHECK(l->cpus[0] == 4u && l->cpus[1] == 5u && l->cpus[2] == 6u);
    }
    CHECK(tuxrtd_registry_find(&r, 11) == NULL);

    /* --- Segundo lease (perfil más exigente), por otra conexión --- */
    const uint32_t cpus_b[3] = { 5u, 6u, 7u };
    uint32_t s2 = tuxrtd_registry_add(&r, 11, 1001,
                                      (uint32_t)TUXRTD_PROFILE_LOW_LATENCY,
                                      cpus_b, 3u);
    CHECK(s2 != 0u);
    CHECK(s2 != s1);
    CHECK(tuxrtd_registry_active(&r) == 2u);

    /* LOW_LATENCY domina aunque su valor numérico sea menor. */
    CHECK(tuxrtd_registry_dominant_profile(&r) ==
          (uint32_t)TUXRTD_PROFILE_LOW_LATENCY);

    /* Unión de CPUs: {4,5,6} U {5,6,7} = {4,5,6,7} (sin duplicados). */
    uint32_t u[TUXRTD_MAX_CPUS];
    uint32_t nu = tuxrtd_registry_union_cpus(&r, u, (uint32_t)TUXRTD_MAX_CPUS);
    CHECK(nu == 4u);
    {
        int found[4] = { 0, 0, 0, 0 };
        for (uint32_t i = 0u; i < nu; i++) {
            if (u[i] >= 4u && u[i] <= 7u) {
                found[u[i] - 4u] = 1;
            }
        }
        CHECK(found[0] && found[1] && found[2] && found[3]);
    }

    /* --- Baja del lease más exigente: domina THROUGHPUT --- */
    CHECK(tuxrtd_registry_remove(&r, 11) == 1);
    CHECK(tuxrtd_registry_active(&r) == 1u);
    CHECK(tuxrtd_registry_dominant_profile(&r) ==
          (uint32_t)TUXRTD_PROFILE_THROUGHPUT);

    /* --- Baja del último lease: estado OFF --- */
    CHECK(tuxrtd_registry_remove(&r, 10) == 1);
    CHECK(tuxrtd_registry_active(&r) == 0u);
    CHECK(tuxrtd_registry_dominant_profile(&r) == (uint32_t)TUXRTD_PROFILE_NONE);
    CHECK(tuxrtd_registry_union_cpus(&r, u, (uint32_t)TUXRTD_MAX_CPUS) == 0u);

    /* --- Saturación de la tabla: no se desborda y rechaza el exceso --- */
    tuxrtd_registry_init(&r);
    uint32_t ok = 0u;
    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CLIENTS + 5u; i++) {
        uint32_t sid = tuxrtd_registry_add(&r, (int)(100 + i), (int32_t)i,
                                           (uint32_t)TUXRTD_PROFILE_LOW_LATENCY,
                                           NULL, 0u);
        if (sid != 0u) {
            ok++;
        }
    }
    CHECK(ok == (uint32_t)TUXRTD_MAX_CLIENTS);
    CHECK(tuxrtd_registry_active(&r) == (uint32_t)TUXRTD_MAX_CLIENTS);

    /* --- Robustez ante nulos --- */
    CHECK(tuxrtd_registry_active(NULL) == 0u);
    CHECK(tuxrtd_registry_remove(NULL, 1) == 0);
    CHECK(tuxrtd_registry_find(NULL, 1) == NULL);
    CHECK(tuxrtd_registry_add(NULL, 1, 1, 1u, NULL, 0u) == 0u);
    CHECK(tuxrtd_registry_dominant_profile(NULL) == (uint32_t)TUXRTD_PROFILE_NONE);
    CHECK(tuxrtd_registry_union_cpus(NULL, u, 4u) == 0u);

    if (g_fails == 0) {
        (void)printf("test_registry: OK\n");
    }
    return (g_fails == 0) ? 0 : 1;
}
