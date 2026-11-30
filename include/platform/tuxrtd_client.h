/*
 * tuxrtd_client.h — Integración de libtuxwarp con el daemon `tuxrtd`.
 *
 * PROPÓSITO
 *   Permitir que una aplicación que usa libtuxwarp pida al daemon `tuxrtd` que
 *   configure el sistema para MÁXIMO RENDIMIENTO (aislamiento de núcleos,
 *   afinidad de IRQ, *governor*, C-states y tiempo real) y, más tarde, que
 *   devuelva el kernel a su funcionamiento NORMAL.
 *
 * MODELO DE CICLO DE VIDA (leases)
 *   `tuxwarp_tuxrtd_max_performance()` crea un *lease* ligado a la conexión. El
 *   daemon mantiene la configuración **mientras exista al menos un lease** y la
 *   revierte automáticamente cuando el último cliente se desconecta —incluida
 *   la terminación anormal del proceso—. Así, "al terminar el/los procesos que
 *   usan la configuración, el kernel vuelve a la normalidad" sin intervención
 *   manual. `tuxwarp_tuxrtd_restore_kernel()` libera el lease de forma explícita.
 *
 * AUTOCONTENIDA
 *   libtuxwarp NO enlaza con libtuxrtd: este módulo replica el protocolo en
 *   `platform/tuxrtd_proto.h` y habla con el daemon por su socket de dominio
 *   Unix. Si el daemon no está presente (o no hay permisos), las funciones
 *   devuelven un `status_t` negativo y el llamante puede degradar (p. ej.
 *   seguir con SCHED_OTHER + afinidad simple).
 *
 * DETERMINISMO / WCET
 *   Sin asignación dinámica: el handle y los resultados los posee el llamante.
 *   Cada operación es 1 transacción (1 send + 1 recv) de tamaño fijo sobre un
 *   socket local, con coste O(1). No se usa en rutas de tiempo real; se invoca
 *   durante la fase de configuración (init) y de parada (shutdown).
 */
#ifndef TUXWARP_PLATFORM_TUXRTD_CLIENT_H
#define TUXWARP_PLATFORM_TUXRTD_CLIENT_H

#include <stdint.h>

#include "libtuxwarp/libtuxwarp.h"
#include "platform/tuxrtd_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Handle del cliente (sin memoria dinámica; el llamante lo posee). */
typedef struct {
    int      fd;            /* descriptor de la conexión al daemon (-1 = cerrado) */
    uint32_t session;       /* id de lease asignado por el daemon (0 = ninguno) */
    uint32_t profile;       /* perfil del lease activo (tuxrtd_profile_t) */
    uint32_t state;         /* último tuxrtd_state_t observado */
    int32_t  last_status;   /* último tuxrtd_err_t recibido */
} tuxwarp_tuxrtd_t;

/* Instantánea del estado agregado del daemon. */
typedef struct {
    uint32_t state;          /* tuxrtd_state_t */
    uint32_t profile;        /* perfil activo */
    uint32_t active_leases;  /* nº de leases vivos */
    uint32_t n_cpus;         /* CPUs efectivamente aisladas */
    uint32_t cpus[TUXRTD_MAX_CPUS];
    char     summary[TUXRTD_TEXT_LEN];
} tuxwarp_tuxrtd_status_t;

/* v0.2 — Resumen de núcleos libres (respuesta a tuxwarp_tuxrtd_query). */
typedef struct {
    uint32_t state;             /* tuxrtd_state_t agregado del daemon */
    uint32_t profile;           /* perfil activo (NONE si OFF) */
    uint32_t active_leases;     /* nº de leases vivos */
    uint32_t n_free;            /* nº de núcleos libres en free_cpus[] */
    uint32_t free_cpus[TUXRTD_MAX_CPUS]; /* núcleos libres, orden de reserva */
    char     summary[TUXRTD_TEXT_LEN];
} tuxwarp_tuxrtd_free_cores_t;

/* v0.2 — Detalle de un núcleo (respuesta a tuxwarp_tuxrtd_core_info). */
typedef struct {
    uint32_t cpu;               /* índice de CPU consultado */
    uint32_t state;             /* tuxrtd_core_state_t */
    uint32_t flags;             /* TUXRTD_COREFLAG_* */
    uint32_t profile;           /* perfil aplicado (NONE si libre) */
    int32_t  pid;               /* PID del dueño (0 si libre) */
    uint32_t uid;               /* UID del dueño (0 si libre) */
    uint32_t session;           /* id de lease del dueño (0 si libre) */
    uint32_t n_siblings;        /* nº de hermanos SMT (incl. la propia CPU) */
    uint32_t siblings[8];       /* índices lógicos de los hermanos SMT */
    char     app_name[TUXRTD_APP_NAME_LEN]; /* nombre de la app dueña */
} tuxwarp_tuxrtd_core_info_t;

/* -------------------------------------------------------------------------- */
/* API                                                                         */
/* -------------------------------------------------------------------------- */

/* Inicializa un handle a un estado seguro (fd = -1). */
API void tuxwarp_tuxrtd_init(tuxwarp_tuxrtd_t* h);

/* ¿Hay un socket de daemon disponible en alguna ruta conocida? (0/1). */
API int tuxwarp_tuxrtd_available(void);

/* Ruta del socket disponible, o NULL si no existe ninguna. Puntero a literal
 * estático: no liberar. */
API const char* tuxwarp_tuxrtd_socket_path(void);

/* Conecta al daemon. `socket_path` NULL => primera ruta disponible.
 * Devuelve SUCCESS o un status_t negativo (ERROR_NOTFOUND si no hay daemon). */
API status_t tuxwarp_tuxrtd_connect(tuxwarp_tuxrtd_t* h, const char* socket_path);

/* Solicita un perfil concreto (crea el lease). `profile`=0 => LOW_LATENCY.
 * `app_name` es el nombre de aplicación registrado como dueño (NULL => genérico).
 * `cpus` NULL y `n_cpus`=0 => el daemon elige las CPUs dedicadas. */
API status_t tuxwarp_tuxrtd_acquire(tuxwarp_tuxrtd_t* h, uint32_t profile,
                                    const char* app_name,
                                    const uint32_t* cpus, uint32_t n_cpus);

/* Atajo de máxima latencia: pide TUXRTD_PROFILE_LOW_LATENCY con CPUs
 * automáticas y se identifica como "libtuxwarp". Es la llamada que un gateway
 * determinista hace al arrancar. */
API status_t tuxwarp_tuxrtd_max_performance(tuxwarp_tuxrtd_t* h);

/* Libera el lease de esta conexión. Si era el último, el daemon restaura el
 * kernel a su estado normal. La conexión permanece abierta. */
API status_t tuxwarp_tuxrtd_restore_kernel(tuxwarp_tuxrtd_t* h);

/* Consulta el estado agregado del daemon. */
API status_t tuxwarp_tuxrtd_status(tuxwarp_tuxrtd_t* h,
                                   tuxwarp_tuxrtd_status_t* out);

/* v0.2 — Consulta los núcleos libres del pool dedicable y el estado agregado.
 * `out->free_cpus[]` viene en el orden en que el broker los reservaría. */
API status_t tuxwarp_tuxrtd_query(tuxwarp_tuxrtd_t* h,
                                  tuxwarp_tuxrtd_free_cores_t* out);

/* v0.2 — Consulta el detalle de un núcleo: uso, dueño (PID/UID/nombre de app),
 * perfil aplicado y topología SMT. `cpu` fuera de rango => ERROR_INVALID. */
API status_t tuxwarp_tuxrtd_core_info(tuxwarp_tuxrtd_t* h, uint32_t cpu,
                                      tuxwarp_tuxrtd_core_info_t* out);

/* Cierra la conexión. Si había un lease activo, el daemon lo libera y, si era
 * el último, restaura el kernel. Idempotente. */
API void tuxwarp_tuxrtd_disconnect(tuxwarp_tuxrtd_t* h);

/* Texto legible de un código de error del protocolo (literal estático). */
API const char* tuxwarp_tuxrtd_strerror(int32_t e);

#ifdef __cplusplus
}
#endif

#endif /* TUXWARP_PLATFORM_TUXRTD_CLIENT_H */
