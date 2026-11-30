/*
 * backend.h — Contrato del backend de plataforma (aplicar/restaurar).
 *
 * Se compila EXACTAMENTE un backend por plataforma:
 *   - backend_linux.c  (Linux: cgroup v2 cpuset, IRQ, governor, C-states, THP)
 *   - backend_macos.c  (XNU: sin aislamiento global -> degrada documentadamente)
 *
 * Todos exponen el mismo contrato. `apply` debe ser idempotente y dejar el
 * sistema restaurable con `restore`. El backend guarda internamente los valores
 * previos para poder revertir exactamente.
 */
#ifndef TUXRTD_BACKEND_H
#define TUXRTD_BACKEND_H

#include "tuxrtd/tuxrtd_proto.h"
#include "profile.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Resultado de aplicar/restaurar. */
typedef struct {
    uint32_t state;                  /* tuxrtd_state_t */
    char     detail[TUXRTD_TEXT_LEN];/* explicación legible */
} tuxrtd_apply_result_t;

/* Nombre del backend ("linux", "macos", "stub"). */
const char* tuxrtd_backend_name(void);

/* Aplica el plan. Devuelve TUXRTD_OK (aunque el estado sea DEGRADED) o un
 * error fatal. En `res` deja el estado efectivo y un motivo legible. */
tuxrtd_err_t tuxrtd_backend_apply(const tuxrtd_plan_t* plan,
                                  tuxrtd_apply_result_t* res);

/* Restaura el estado previo. Idempotente: si no había nada activo, no hace
 * nada y devuelve TUXRTD_OK. */
tuxrtd_err_t tuxrtd_backend_restore(tuxrtd_apply_result_t* res);

/* ¿Hay alguna configuración aplicada por este backend? */
int tuxrtd_backend_is_active(void);

#ifdef __cplusplus
}
#endif

#endif /* TUXRTD_BACKEND_H */
