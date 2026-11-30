/*
 * tuxrtd.h — API pública del cliente de control `libtuxrtd` (C11).
 *
 * PROPÓSITO
 *   Permitir que cualquier proceso pida al daemon `tuxrtd` que aplique (y luego
 *   revierta) la configuración de máximo rendimiento del sistema: aislamiento de
 *   núcleos, afinidad de IRQ, *governor*, C-states y tiempo real.
 *
 * MODELO DE CICLO DE VIDA (leases)
 *   `tuxrtd_acquire()` crea un *lease* ligado a la conexión. El daemon mantiene
 *   la configuración **mientras exista al menos un lease activo** y la revierte
 *   automáticamente cuando el último cliente se desconecta —incluida la
 *   terminación anormal del proceso (el cierre del socket lo detecta el daemon).
 *   Así, "al terminar el/los procesos que usan la configuración, el kernel
 *   vuelve a funcionar con normalidad" sin intervención manual.
 *
 * RESILIENCIA
 *   Ninguna función aborta el proceso: todos los fallos se reportan como
 *   `tuxrtd_err_t`. Si el daemon no está presente, `tuxrtd_connect()` devuelve
 *   `TUXRTD_E_IO` y el llamante puede degradar (p. ej. libtuxwarp sigue en
 *   SCHED_OTHER + afinidad simple).
 *
 * DETERMINISMO / WCET
 *   Sin asignación dinámica: el cliente es una estructura de tamaño fijo que el
 *   llamante posee. Cada llamada hace 1 transacción (1 send + 1 recv) sobre
 *   socket de dominio Unix local, con coste O(1).
 */
#ifndef TUXRTD_TUXRTD_H
#define TUXRTD_TUXRTD_H

#include <stdint.h>
#include "tuxrtd_proto.h"

/* Marca de exportación/importación de la ABI pública. La biblioteca se compila
 * con visibilidad oculta (`C_VISIBILITY_PRESET hidden`); las funciones de esta
 * API deben exportarse explícitamente para poder enlazarse desde los
 * consumidores (tuxrtdctl, libtuxwarp, plugins, wrappers). */
#if defined(__GNUC__) || defined(__clang__)
#define TUXRTD_API __attribute__((visibility("default")))
#else
#define TUXRTD_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------- */
/* Tipos públicos                                                              */
/* -------------------------------------------------------------------------- */

/* Cliente de control. El llamante lo posee; no hay memoria dinámica. */
typedef struct {
    int      fd;            /* descriptor de la conexión al daemon (-1 = cerrado) */
    uint32_t session;       /* id de lease asignado por el daemon (0 = ninguno) */
    uint32_t profile;       /* perfil del lease activo */
    uint32_t state;         /* tuxrtd_state_t observado */
    int32_t  last_status;   /* último tuxrtd_err_t recibido */
} tuxrtd_client_t;

/* Solicitud de adquisición. */
typedef struct {
    uint32_t        profile;  /* tuxrtd_profile_t; 0 => LOW_LATENCY */
    uint32_t        flags;    /* TUXRTD_FLAG_* */
    const uint32_t* cpus;     /* lista explícita de CPUs (NULL y n_cpus=0 => auto) */
    uint32_t        n_cpus;   /* nº de elementos válidos en cpus[] */
} tuxrtd_request_t;

/* Instantánea del estado del daemon. */
typedef struct {
    uint32_t state;          /* tuxrtd_state_t */
    uint32_t profile;        /* perfil activo */
    uint32_t active_leases;  /* nº de leases vivos */
    uint32_t n_cpus;         /* CPUs efectivamente aisladas */
    uint32_t cpus[TUXRTD_MAX_CPUS];
    char     summary[TUXRTD_TEXT_LEN];
} tuxrtd_status_t;

/* -------------------------------------------------------------------------- */
/* API                                                                         */
/* -------------------------------------------------------------------------- */

/* Inicializa una estructura de cliente a un estado seguro (fd = -1). */
TUXRTD_API void tuxrtd_client_init(tuxrtd_client_t* c);

/* Ruta del socket disponible (sondea las rutas conocidas). Devuelve NULL si no
 * existe ninguna. El puntero apunta a un literal estático: no liberar. */
TUXRTD_API const char* tuxrtd_default_socket(void);

/* Conecta al daemon. `socket_path` NULL => tuxrtd_default_socket().
 * Devuelve TUXRTD_OK o un error (TUXRTD_E_IO si el daemon no está). */
TUXRTD_API tuxrtd_err_t tuxrtd_connect(tuxrtd_client_t* c, const char* socket_path);

/* Handshake de versión. Opcional: acquire/status lo hacen implícitamente. */
TUXRTD_API tuxrtd_err_t tuxrtd_hello(tuxrtd_client_t* c);

/* Solicita la aplicación del perfil (crea el lease). */
TUXRTD_API tuxrtd_err_t tuxrtd_acquire(tuxrtd_client_t* c, const tuxrtd_request_t* req);

/* Libera el lease de esta conexión (la conexión sigue abierta). */
TUXRTD_API tuxrtd_err_t tuxrtd_release(tuxrtd_client_t* c);

/* Consulta el estado agregado del daemon. */
TUXRTD_API tuxrtd_err_t tuxrtd_status(tuxrtd_client_t* c, tuxrtd_status_t* out);

/* Orden administrativa: pedir al daemon que restaure el kernel y termine.
 * Requiere privilegios de root en el lado del daemon (devuelve TUXRTD_E_PERM si
 * el peer no es root). El daemon responde antes de salir. */
TUXRTD_API tuxrtd_err_t tuxrtd_shutdown(tuxrtd_client_t* c);

/* Cierra la conexión. Si había un lease activo, el daemon lo libera y, si era
 * el último, restaura el kernel. Idempotente. */
TUXRTD_API void tuxrtd_disconnect(tuxrtd_client_t* c);

/* Texto legible de un código de error (literal estático). */
TUXRTD_API const char* tuxrtd_strerror(tuxrtd_err_t e);

#ifdef __cplusplus
}
#endif

#endif /* TUXRTD_TUXRTD_H */
