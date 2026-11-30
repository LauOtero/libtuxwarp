/*
 * backend_macos.c — Backend de plataforma macOS (XNU) para tuxrtd.
 *
 * PROPÓSITO
 *   En macOS el kernel XNU NO permite aislar núcleos ni expulsar hilos del
 *   sistema —ni siquiera como root—: no existen cgroup v2, `isolcpus` ni
 *   afinidad de IRQ. Lo máximo disponible es solicitar al planificador de Apple
 *   una *política de tiempo real* por hilo (THREAD_TIME_CONSTRAINT_POLICY), que
 *   NO aísla un núcleo sino que informa de las cotas temporales. Esa política la
 *   aplica cada proceso cliente sobre sus propios hilos (sección §9 del
 *   documento rector); el daemon no puede hacerlo por ellos.
 *
 *   Por tanto este backend NO mantiene configuración global persistente: su
 *   `apply` reporta DEGRADED con una explicación y `restore` es un no-op. El
 *   cliente (libtuxwarp) sigue operando con la cota concedida por Mach.
 *
 * DETERMINISMO / WCET
 *   Sin asignación dinámica. Funciones constantes (O(1)); WCET despreciable.
 *
 * SIDE EFFECTS
 *   Ninguno: únicamente registro (log) y escritura del motivo en el resultado.
 */
#define _POSIX_C_SOURCE 200809L

#include "backend.h"
#include "tuxrtd/log.h"

#include <stddef.h>
#include <stdio.h>

/* No hay estado persistente en macOS: nada que revertir a nivel de sistema. */
static int g_active = 0;

const char* tuxrtd_backend_name(void)
{
    return "macos";
}

tuxrtd_err_t tuxrtd_backend_apply(const tuxrtd_plan_t* plan,
                                  tuxrtd_apply_result_t* res)
{
    if (plan == NULL || res == NULL) {
        return TUXRTD_E_INVALID;
    }

    /* XNU no aísla núcleos ni expulsa hilos: degradación documentada. El cliente
     * aplica THREAD_TIME_CONSTRAINT_POLICY sobre sus propios hilos. */
    res->state = (uint32_t)TUXRTD_STATE_DEGRADED;
    (void)snprintf(res->detail, sizeof res->detail,
                   "XNU no aisla nucleos; el cliente usa politica Mach RT "
                   "(THREAD_TIME_CONSTRAINT_POLICY)");

    g_active = 1;
    TUXRTD_LOGW("backend macos: aislamiento no disponible (perfil=%u)",
                (unsigned)plan->profile);
    return TUXRTD_OK;
}

tuxrtd_err_t tuxrtd_backend_restore(tuxrtd_apply_result_t* res)
{
    if (res == NULL) {
        return TUXRTD_E_INVALID;
    }
    res->state = (uint32_t)TUXRTD_STATE_OFF;
    (void)snprintf(res->detail, sizeof res->detail,
                   "macOS: sin estado global que restaurar");
    g_active = 0;
    TUXRTD_LOGI("backend macos: restaurado (no-op)");
    return TUXRTD_OK;
}

int tuxrtd_backend_is_active(void)
{
    return g_active;
}
