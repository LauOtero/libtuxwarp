/*
 * tuxrtd_client.c — Cliente del daemon `tuxrtd` para libtuxwarp.
 *
 * PROPÓSITO
 *   Implementar `platform/tuxrtd_client.h`: pedir al daemon la configuración de
 *   máximo rendimiento (aislamiento de núcleos, IRQ, governor, C-states, RT) y,
 *   después, devolver el kernel a su estado normal. libtuxwarp es autocontenida:
 *   este módulo replica el protocolo (platform/tuxrtd_proto.h) y NO enlaza con
 *   libtuxrtd.
 *
 * DETERMINISMO / WCET
 *   Sin asignación dinámica: el estado vive en el handle del llamante. Cada
 *   operación es 1 transacción (1 send + 1 recv) de tamaño fijo sobre socket de
 *   dominio Unix local. Los bucles de I/O están acotados por
 *   sizeof(tuxrtd_msg_t) y manejan EINTR; no hay recursión.
 *
 * SIDE EFFECTS
 *   Abre/cierra un descriptor de socket. Al pedir el perfil, el daemon modifica
 *   el estado del kernel (cpuset, IRQ, governor…); al liberar el último lease,
 *   el kernel se restaura.
 */

#include "platform/tuxrtd_client.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#define TUXRTD_MSG_SIZE ((size_t)sizeof(tuxrtd_msg_t))

/* Rutas conocidas, en orden de preferencia. */
static const char* const k_paths[] = {
    TUXRTD_SOCKET_PATH_DEFAULT,
    TUXRTD_SOCKET_PATH_ALT,
    TUXRTD_SOCKET_PATH_USER,
};
#define TUXRTD_N_PATHS (sizeof k_paths / sizeof k_paths[0])

/* -------------------------------------------------------------------------- */
/* Mapeo de errores del protocolo a la escala status_t de libtuxwarp.          */
/* -------------------------------------------------------------------------- */
static status_t map_err(int32_t e)
{
    switch ((tuxrtd_err_t)e) {
        case TUXRTD_OK:         return SUCCESS;
        case TUXRTD_E_PROTO:    return ERROR_CORRUPT;
        case TUXRTD_E_VERSION:  return ERROR_NOTSUP;
        case TUXRTD_E_INVALID:  return ERROR_INVALID;
        case TUXRTD_E_NOTSUP:   return ERROR_NOTSUP;
        case TUXRTD_E_PERM:     return ERROR_NOTSUP; /* sin privilegios => no disponible */
        case TUXRTD_E_BUSY:     return ERROR_FULL;
        case TUXRTD_E_IO:       return ERROR_IO;
        case TUXRTD_E_NOTFOUND: return ERROR_NOTFOUND;
        case TUXRTD_E_INTERNAL: return ERROR_STATE;
        default:                return ERROR_INVALID;
    }
}

/* -------------------------------------------------------------------------- */
/* I/O de mensajes completos (framing por tamaño fijo)                         */
/* -------------------------------------------------------------------------- */
static int write_all(int fd, const void* buf, size_t len)
{
    const unsigned char* p = (const unsigned char*)buf;
    size_t off = 0u;

    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int read_all(int fd, void* buf, size_t len)
{
    unsigned char* p = (unsigned char*)buf;
    size_t off = 0u;

    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            /* Cierre limpio sólo si no se leyó nada del mensaje. */
            return (off == 0u) ? 1 : -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int msg_send(int fd, const tuxrtd_msg_t* m)
{
    if (fd < 0 || m == NULL) {
        return -1;
    }
    return write_all(fd, m, TUXRTD_MSG_SIZE);
}

static int msg_recv(int fd, tuxrtd_msg_t* m)
{
    if (fd < 0 || m == NULL) {
        return -1;
    }
    return read_all(fd, m, TUXRTD_MSG_SIZE);
}

/* -------------------------------------------------------------------------- */
/* API pública                                                                 */
/* -------------------------------------------------------------------------- */
void tuxwarp_tuxrtd_init(tuxwarp_tuxrtd_t* h)
{
    if (h == NULL) {
        return;
    }
    h->fd          = -1;
    h->session     = 0u;
    h->profile     = (uint32_t)TUXRTD_PROFILE_NONE;
    h->state       = (uint32_t)TUXRTD_STATE_OFF;
    h->last_status = (int32_t)TUXRTD_OK;
}

const char* tuxwarp_tuxrtd_socket_path(void)
{
    for (size_t i = 0u; i < TUXRTD_N_PATHS; i++) {
        if (access(k_paths[i], F_OK) == 0) {
            return k_paths[i];
        }
    }
    return NULL;
}

int tuxwarp_tuxrtd_available(void)
{
    return (tuxwarp_tuxrtd_socket_path() != NULL) ? 1 : 0;
}

status_t tuxwarp_tuxrtd_connect(tuxwarp_tuxrtd_t* h, const char* socket_path)
{
    if (h == NULL) {
        return ERROR_INVALID;
    }
    tuxwarp_tuxrtd_init(h);

    const char* path = socket_path;
    if (path == NULL) {
        path = tuxwarp_tuxrtd_socket_path();
    }
    if (path == NULL) {
        h->last_status = (int32_t)TUXRTD_E_NOTFOUND;
        return ERROR_NOTFOUND;
    }
    if (strlen(path) >= sizeof(((struct sockaddr_un*)0)->sun_path)) {
        h->last_status = (int32_t)TUXRTD_E_INVALID;
        return ERROR_INVALID;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        h->last_status = (int32_t)TUXRTD_E_IO;
        return ERROR_IO;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    (void)memcpy(addr.sun_path, path, strlen(path));

    if (connect(fd, (struct sockaddr*)&addr, sizeof addr) != 0) {
        (void)close(fd);
        h->last_status = (int32_t)TUXRTD_E_IO;
        return ERROR_IO;
    }

    h->fd          = fd;
    h->last_status = (int32_t)TUXRTD_OK;
    return SUCCESS;
}

/* Transacción: envía `m` y deja la respuesta en `m`. Devuelve status_t. */
static status_t transact(tuxwarp_tuxrtd_t* h, tuxrtd_msg_t* m)
{
    if (h == NULL || m == NULL || h->fd < 0) {
        return ERROR_IO;
    }
    if (msg_send(h->fd, m) != 0) {
        h->last_status = (int32_t)TUXRTD_E_IO;
        return ERROR_IO;
    }

    tuxrtd_msg_t rsp;
    int rc = msg_recv(h->fd, &rsp);
    if (rc != 0) { /* -1 error, 1 cierre sin mensaje */
        h->last_status = (int32_t)TUXRTD_E_IO;
        return ERROR_IO;
    }
    if (!tuxrtd_msg_valid(&rsp)) {
        h->last_status = (int32_t)TUXRTD_E_PROTO;
        return ERROR_CORRUPT;
    }
    *m = rsp;

    h->last_status = rsp.status;
    h->state       = rsp.state;
    return map_err(rsp.status);
}

status_t tuxwarp_tuxrtd_acquire(tuxwarp_tuxrtd_t* h, uint32_t profile,
                                const char* app_name,
                                const uint32_t* cpus, uint32_t n_cpus)
{
    if (h == NULL) {
        return ERROR_INVALID;
    }
    if (n_cpus > (uint32_t)TUXRTD_MAX_CPUS) {
        return ERROR_INVALID;
    }
    if (n_cpus > 0u && cpus == NULL) {
        return ERROR_INVALID;
    }
    if (h->fd < 0) {
        return ERROR_IO;
    }

    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_ACQUIRE);
    /* profile 0 => LOW_LATENCY (perfil por defecto razonable). */
    m.profile = (profile == (uint32_t)TUXRTD_PROFILE_NONE)
                    ? (uint32_t)TUXRTD_PROFILE_LOW_LATENCY : profile;
    m.flags   = TUXRTD_FLAG_NONE;
    m.pid     = (int32_t)getpid();
    for (uint32_t i = 0u; i < n_cpus; i++) {
        m.cpus[i] = cpus[i];
    }
    m.n_cpus = n_cpus;
    /* v0.2: nombre de aplicación (dueño del lease) viaja en `text`. */
    tuxrtd_msg_set_text(&m, app_name);

    status_t st = transact(h, &m);
    if (st == SUCCESS) {
        h->session = m.session;
        h->profile = m.profile;
    }
    return st;
}

status_t tuxwarp_tuxrtd_max_performance(tuxwarp_tuxrtd_t* h)
{
    return tuxwarp_tuxrtd_acquire(h, (uint32_t)TUXRTD_PROFILE_LOW_LATENCY,
                                  "libtuxwarp", NULL, 0u);
}

status_t tuxwarp_tuxrtd_restore_kernel(tuxwarp_tuxrtd_t* h)
{
    if (h == NULL) {
        return ERROR_INVALID;
    }
    if (h->fd < 0) {
        return ERROR_IO;
    }
    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_RELEASE);
    m.session = h->session;

    status_t st = transact(h, &m);
    if (st == SUCCESS) {
        h->session = 0u;
        h->profile = (uint32_t)TUXRTD_PROFILE_NONE;
    }
    return st;
}

status_t tuxwarp_tuxrtd_status(tuxwarp_tuxrtd_t* h,
                               tuxwarp_tuxrtd_status_t* out)
{
    if (h == NULL || out == NULL) {
        return ERROR_INVALID;
    }
    if (h->fd < 0) {
        return ERROR_IO;
    }
    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_STATUS);

    status_t st = transact(h, &m);
    if (st != SUCCESS) {
        return st;
    }

    out->state         = m.state;
    out->profile       = m.profile;
    out->active_leases = m.seq; /* el daemon anota el nº de leases en `seq` */
    out->n_cpus        = m.n_cpus;
    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CPUS; i++) {
        out->cpus[i] = m.cpus[i];
    }
    size_t i = 0u;
    for (; i < sizeof out->summary - 1u && m.text[i] != '\0'; i++) {
        out->summary[i] = m.text[i];
    }
    out->summary[i] = '\0';
    return SUCCESS;
}

status_t tuxwarp_tuxrtd_query(tuxwarp_tuxrtd_t* h,
                              tuxwarp_tuxrtd_free_cores_t* out)
{
    if (h == NULL || out == NULL) {
        return ERROR_INVALID;
    }
    if (h->fd < 0) {
        return ERROR_IO;
    }
    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_QUERY);

    status_t st = transact(h, &m);
    if (st != SUCCESS) {
        return st;
    }
    if (m.cmd != (uint16_t)TUXRTD_RSP_CORES) {
        return ERROR_CORRUPT;
    }

    out->state         = m.state;
    out->profile       = m.profile;
    out->active_leases = m.seq; /* el daemon anota el nº de leases en `seq` */
    out->n_free        = m.n_cpus;
    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CPUS; i++) {
        out->free_cpus[i] = (i < m.n_cpus) ? m.cpus[i] : 0u;
    }
    size_t i = 0u;
    for (; i < sizeof out->summary - 1u && m.text[i] != '\0'; i++) {
        out->summary[i] = m.text[i];
    }
    out->summary[i] = '\0';
    return SUCCESS;
}

status_t tuxwarp_tuxrtd_core_info(tuxwarp_tuxrtd_t* h, uint32_t cpu,
                                  tuxwarp_tuxrtd_core_info_t* out)
{
    if (h == NULL || out == NULL) {
        return ERROR_INVALID;
    }
    if (h->fd < 0) {
        return ERROR_IO;
    }
    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_COREINFO);
    m.cpus[0] = cpu;   /* COREINFO: cpus[0] = índice de CPU consultado */
    m.n_cpus  = 1u;

    status_t st = transact(h, &m);
    if (st != SUCCESS) {
        return st;
    }
    if (m.cmd != (uint16_t)TUXRTD_RSP_CORES) {
        return ERROR_CORRUPT;
    }

    out->cpu     = m.cpus[0];   /* eco del índice consultado */
    out->state   = m.state;
    out->flags   = m.flags;
    out->profile = m.profile;
    out->pid     = m.pid;
    out->uid     = m.cpus[1];   /* UID del dueño (0 si libre) */
    out->session = m.session;

    uint32_t ns = m.cpus[2];    /* nº de hermanos SMT (incl. la propia) */
    if (ns > 8u) {
        ns = 8u;
    }
    out->n_siblings = ns;
    for (uint32_t i = 0u; i < 8u; i++) {
        out->siblings[i] = (i < ns) ? m.cpus[3u + i] : 0u;
    }
    size_t i = 0u;
    for (; i < sizeof out->app_name - 1u && m.text[i] != '\0'; i++) {
        out->app_name[i] = m.text[i];
    }
    out->app_name[i] = '\0';
    return SUCCESS;
}

void tuxwarp_tuxrtd_disconnect(tuxwarp_tuxrtd_t* h)
{
    if (h == NULL) {
        return;
    }
    if (h->fd >= 0) {
        /* RELEASE best-effort: libera el lease si sigue vivo; si el daemon ya
         * lo limpió, el simple cierre del socket basta para que restaure. */
        if (h->session != 0u) {
            tuxrtd_msg_t m;
            tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_RELEASE);
            m.session = h->session;
            if (msg_send(h->fd, &m) == 0) {
                tuxrtd_msg_t rsp;
                (void)msg_recv(h->fd, &rsp);
            }
        }
        (void)close(h->fd);
        h->fd = -1;
    }
    tuxwarp_tuxrtd_init(h);
}

const char* tuxwarp_tuxrtd_strerror(int32_t e)
{
    switch ((tuxrtd_err_t)e) {
        case TUXRTD_OK:         return "ok";
        case TUXRTD_E_PROTO:    return "mensaje de protocolo corrupto";
        case TUXRTD_E_VERSION:  return "version de protocolo incompatible";
        case TUXRTD_E_INVALID:  return "parametros invalidos";
        case TUXRTD_E_NOTSUP:   return "operacion no soportada en esta plataforma";
        case TUXRTD_E_PERM:     return "privilegios insuficientes";
        case TUXRTD_E_BUSY:     return "recurso ocupado por una peticion incompatible";
        case TUXRTD_E_IO:       return "error de E/S (daemon ausente?)";
        case TUXRTD_E_NOTFOUND: return "lease o sesion inexistente";
        case TUXRTD_E_INTERNAL: return "fallo interno del daemon";
        default:                return "error desconocido";
    }
}
