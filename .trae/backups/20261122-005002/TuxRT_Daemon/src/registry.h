/*
 * registry.h — Registro de leases (clientes) y agregación de estado.
 *
 * Tabla de tamaño fijo (sin asignación dinámica). Cada conexión con un lease
 * activo ocupa una entrada. El estado del sistema se deriva del conjunto de
 * leases: mientras haya ≥ 1, la configuración permanece aplicada; al quedar 0,
 * el servidor invoca la restauración.
 */
#ifndef TUXRTD_REGISTRY_H
#define TUXRTD_REGISTRY_H

#include "tuxrtd/tuxrtd_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TUXRTD_MAX_CLIENTS 64u

typedef struct {
    int      fd;        /* descriptor de la conexión del lease (-1 = libre) */
    int32_t  pid;       /* PID del cliente (informativo) */
    uint32_t session;   /* id de lease */
    uint32_t profile;   /* perfil solicitado */
    uint32_t n_cpus;    /* CPUs solicitadas en este lease (0 => auto) */
    uint32_t cpus[TUXRTD_MAX_CPUS];
    int      active;    /* 1 = lease vivo */
} tuxrtd_lease_t;

typedef struct {
    tuxrtd_lease_t leases[TUXRTD_MAX_CLIENTS];
    uint32_t       count;   /* nº de leases activos */
    uint32_t       next_session;
    /* Estado agregado del último apply/restore, para STATUS. */
    uint32_t       state;                    /* tuxrtd_state_t */
    uint32_t       profile;                  /* perfil activo (0 si OFF) */
    uint32_t       n_cpus;
    uint32_t       cpus[TUXRTD_MAX_CPUS];
    char           detail[TUXRTD_TEXT_LEN];
} tuxrtd_registry_t;

/* Inicializa el registro (todos los slots libres). */
void tuxrtd_registry_init(tuxrtd_registry_t* r);

/* Añade un lease para `fd`. `cpus`/`n_cpus` pueden ir vacíos (0 => auto).
 * Devuelve el session id (>0) o 0 si no hay hueco. */
uint32_t tuxrtd_registry_add(tuxrtd_registry_t* r, int fd, int32_t pid,
                             uint32_t profile,
                             const uint32_t* cpus, uint32_t n_cpus);

/* Busca el lease de `fd` (NULL si no existe). */
tuxrtd_lease_t* tuxrtd_registry_find(tuxrtd_registry_t* r, int fd);

/* Elimina el lease de `fd`. Devuelve 1 si lo eliminó, 0 si no existía. */
int tuxrtd_registry_remove(tuxrtd_registry_t* r, int fd);

/* Nº de leases activos. */
uint32_t tuxrtd_registry_active(const tuxrtd_registry_t* r);

/* Perfil dominante entre los leases activos (el de mayor "peso"; empate =>
 * el de mayor valor). Devuelve TUXRTD_PROFILE_NONE si no hay leases. */
uint32_t tuxrtd_registry_dominant_profile(const tuxrtd_registry_t* r);

/* Unión de las CPUs solicitadas por los leases activos, copiada a out[].
 * Devuelve el número de CPUs distintas (máx. cap). */
uint32_t tuxrtd_registry_union_cpus(const tuxrtd_registry_t* r,
                                    uint32_t* out, uint32_t cap);

#ifdef __cplusplus
}
#endif

#endif /* TUXRTD_REGISTRY_H */
