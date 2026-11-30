/*
 * profile.c — Construcción del plan de configuración.
 *
 * PROPÓSITO
 *   Traducir una petición del cliente (perfil + lista opcional de CPUs) a un
 *   plan inmutable listo para el backend. Si el cliente no fija CPUs, se usa la
 *   recomendación de topología (CPUs dedicadas) calculada por `discover`.
 *
 * DETERMINISMO / WCET
 *   Sin asignación dinámica. Bucles acotados por TUXRTD_MAX_CPUS. La deduplicación
 *   es O(n^2) con n ≤ 128 (cota fija y pequeña), sin recursión.
 *
 * SIDE EFFECTS
 *   Ninguno fuera de los búferes del llamante.
 */
#define _POSIX_C_SOURCE 200809L

#include "profile.h"
#include "discover.h"

#include <stddef.h>

/* Copia `s` en `dst` garantizando terminación NUL y sin desbordar. */
static void copy_str(char* dst, size_t cap, const char* s)
{
    if (dst == NULL || cap == 0u) {
        return;
    }
    size_t i = 0u;
    if (s != NULL) {
        for (; i < cap - 1u && s[i] != '\0'; i++) {
            dst[i] = s[i];
        }
    }
    dst[i] = '\0';
}

/* ¿La CPU `cpu` ya está presente en out[0..n)? Búsqueda lineal acotada. */
static int contains(const uint32_t* out, uint32_t n, uint32_t cpu)
{
    for (uint32_t i = 0u; i < n; i++) {
        if (out[i] == cpu) {
            return 1;
        }
    }
    return 0;
}

/* Copia sin duplicados y con cota. Devuelve el número copiado. */
static uint32_t copy_unique(uint32_t* out, uint32_t cap,
                            const uint32_t* in, uint32_t n)
{
    uint32_t k = 0u;
    for (uint32_t i = 0u; i < n && k < cap; i++) {
        if (!contains(out, k, in[i])) {
            out[k++] = in[i];
        }
    }
    return k;
}

tuxrtd_err_t tuxrtd_plan_build(tuxrtd_plan_t* plan,
                               uint32_t profile,
                               const uint32_t* cpus,
                               uint32_t n_cpus,
                               uint32_t n_cores,
                               char* why,
                               size_t why_len)
{
    if (plan == NULL) {
        return TUXRTD_E_INVALID;
    }

    /* Perfil válido: NONE no genera plan (no hay nada que aplicar). */
    if (profile != (uint32_t)TUXRTD_PROFILE_LOW_LATENCY &&
        profile != (uint32_t)TUXRTD_PROFILE_THROUGHPUT) {
        if (why != NULL && why_len > 0u) {
            copy_str(why, why_len, "perfil invalido");
        }
        return TUXRTD_E_INVALID;
    }

    plan->profile = profile;
    plan->n_cpus  = 0u;
    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CPUS; i++) {
        plan->cpus[i] = 0u;
    }

    if (cpus != NULL && n_cpus > 0u) {
        /* Lista explícita del cliente: se deduplica y se acota. */
        uint32_t cap = (n_cpus < (uint32_t)TUXRTD_MAX_CPUS)
                           ? n_cpus : (uint32_t)TUXRTD_MAX_CPUS;
        plan->n_cpus = copy_unique(plan->cpus, (uint32_t)TUXRTD_MAX_CPUS,
                                   cpus, cap);
        if (why != NULL && why_len > 0u) {
            copy_str(why, why_len, "CPUs explicitas del cliente");
        }
        if (plan->n_cpus == 0u) {
            return TUXRTD_E_INVALID;
        }
        return TUXRTD_OK;
    }

    /* Auto: usar la recomendación de topología (hasta `n_cores` núcleos
     * físicos completos, nunca el núcleo de periféricos). */
    plan->n_cpus = tuxrtd_discover_recommend(plan->cpus,
                                             (uint32_t)TUXRTD_MAX_CPUS,
                                             n_cores);
    if (why != NULL && why_len > 0u) {
        if (plan->n_cpus == 0u) {
            copy_str(why, why_len,
                     "sin CPUs dedicadas recomendadas (sistema pequeno)");
        } else {
            copy_str(why, why_len,
                     "CPUs dedicadas por topologia (isolcpus o N nucleos fisicos)");
        }
    }
    return TUXRTD_OK;
}
