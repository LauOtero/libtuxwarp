/*
 * test_profile.c — Pruebas de la construcción del plan de configuración.
 *
 * Cubre: rechazo de perfiles inválidos, deduplicación de la lista explícita de
 * CPUs, acotado a TUXRTD_MAX_CPUS, resolución automática por topología y
 * validación de los argumentos de salida.
 */
#define _POSIX_C_SOURCE 200809L

#include "profile.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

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
    tuxrtd_plan_t plan;
    char why[TUXRTD_TEXT_LEN];

    /* --- Perfil inválido (NONE / fuera de rango) --- */
    why[0] = '\0';
    CHECK(tuxrtd_plan_build(&plan, (uint32_t)TUXRTD_PROFILE_NONE, NULL, 0u, 0u,
                            why, sizeof why) == TUXRTD_E_INVALID);
    CHECK(why[0] != '\0');
    CHECK(tuxrtd_plan_build(&plan, 99u, NULL, 0u, 0u, why, sizeof why) ==
          TUXRTD_E_INVALID);

    /* --- Plan nulo --- */
    CHECK(tuxrtd_plan_build(NULL, (uint32_t)TUXRTD_PROFILE_LOW_LATENCY, NULL,
                            0u, 0u, NULL, 0u) == TUXRTD_E_INVALID);

    /* --- Lista explícita con duplicados: se deduplica --- */
    const uint32_t in[6] = { 7u, 4u, 7u, 5u, 4u, 6u };
    CHECK(tuxrtd_plan_build(&plan, (uint32_t)TUXRTD_PROFILE_LOW_LATENCY,
                            in, 6u, 0u, why, sizeof why) == TUXRTD_OK);
    CHECK(plan.profile == (uint32_t)TUXRTD_PROFILE_LOW_LATENCY);
    CHECK(plan.n_cpus == 4u);
    /* Comprueba que no hay repetidos. */
    for (uint32_t i = 0u; i < plan.n_cpus; i++) {
        for (uint32_t j = i + 1u; j < plan.n_cpus; j++) {
            if (plan.cpus[i] == plan.cpus[j]) {
                CHECK(0);
            }
        }
    }
    CHECK(why[0] != '\0');

    /* --- Lista explícita acotada a TUXRTD_MAX_CPUS --- */
    uint32_t many[TUXRTD_MAX_CPUS + 16u];
    for (uint32_t i = 0u; i < (uint32_t)(sizeof many / sizeof many[0]); i++) {
        many[i] = i;
    }
    CHECK(tuxrtd_plan_build(&plan, (uint32_t)TUXRTD_PROFILE_THROUGHPUT,
                            many, (uint32_t)(sizeof many / sizeof many[0]),
                            0u, NULL, 0u) == TUXRTD_OK);
    CHECK(plan.n_cpus == (uint32_t)TUXRTD_MAX_CPUS);

    /* --- Resolución automática por topología --- */
    why[0] = '\0';
    CHECK(tuxrtd_plan_build(&plan, (uint32_t)TUXRTD_PROFILE_LOW_LATENCY,
                            NULL, 0u, 0u, why, sizeof why) == TUXRTD_OK);
    CHECK(plan.n_cpus <= (uint32_t)TUXRTD_MAX_CPUS);
    CHECK(why[0] != '\0'); /* siempre se documenta el motivo */
    for (uint32_t i = 0u; i < plan.n_cpus; i++) {
        for (uint32_t j = i + 1u; j < plan.n_cpus; j++) {
            if (plan.cpus[i] == plan.cpus[j]) {
                CHECK(0);
            }
        }
    }

    /* --- n_cores explícito (1 núcleo físico): el plan sigue siendo válido --- */
    CHECK(tuxrtd_plan_build(&plan, (uint32_t)TUXRTD_PROFILE_LOW_LATENCY,
                            NULL, 0u, 1u, why, sizeof why) == TUXRTD_OK);
    CHECK(plan.n_cpus <= (uint32_t)TUXRTD_MAX_CPUS);

    /* --- n_cpus > 0 pero cpus == NULL: se trata como automático --- */
    CHECK(tuxrtd_plan_build(&plan, (uint32_t)TUXRTD_PROFILE_LOW_LATENCY,
                            NULL, 8u, 0u, NULL, 0u) == TUXRTD_OK);

    /* --- why/why_len degenerados no deben causar fallo --- */
    CHECK(tuxrtd_plan_build(&plan, (uint32_t)TUXRTD_PROFILE_LOW_LATENCY,
                            in, 6u, 0u, NULL, 0u) == TUXRTD_OK);
    CHECK(tuxrtd_plan_build(&plan, (uint32_t)TUXRTD_PROFILE_LOW_LATENCY,
                            in, 6u, 0u, why, 0u) == TUXRTD_OK);

    if (g_fails == 0) {
        (void)printf("test_profile: OK\n");
    }
    return (g_fails == 0) ? 0 : 1;
}
