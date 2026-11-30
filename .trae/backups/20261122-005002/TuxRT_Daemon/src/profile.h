/*
 * profile.h — Construcción del "plan" de configuración a partir de un perfil.
 *
 * Un plan es la descripción inmutable de lo que el backend debe aplicar: el
 * perfil lógico y el conjunto de CPUs objetivo (resuelto a partir de la
 * topología si el cliente no lo especifica). Resolver el plan antes de aplicar
 * separa la política (qué queremos) del mecanismo (cómo se escribe en sysfs).
 */
#ifndef TUXRTD_PROFILE_H
#define TUXRTD_PROFILE_H

#include "tuxrtd/tuxrtd_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t profile;                  /* tuxrtd_profile_t */
    uint32_t n_cpus;                   /* CPUs objetivo (0 => auto) */
    uint32_t cpus[TUXRTD_MAX_CPUS];    /* lista de CPUs (sin duplicados) */
} tuxrtd_plan_t;

/* Construye un plan. Si n_cpus == 0, se usa la recomendación de topología
 * (CPUs dedicadas) eligiendo hasta `n_cores` NÚCLEOS FÍSICOS completos
 * (0 => TUXRTD_RT_CORES_DEFAULT, 2). `n_cores` se ignora cuando el cliente fija
 * la lista explícita de CPUs. Escribe en `why` (si no es NULL) el motivo de la
 * elección. Devuelve TUXRTD_OK o TUXRTD_E_INVALID. */
tuxrtd_err_t tuxrtd_plan_build(tuxrtd_plan_t* plan,
                               uint32_t profile,
                               const uint32_t* cpus,
                               uint32_t n_cpus,
                               uint32_t n_cores,
                               char* why,
                               size_t why_len);

#ifdef __cplusplus
}
#endif

#endif /* TUXRTD_PROFILE_H */
