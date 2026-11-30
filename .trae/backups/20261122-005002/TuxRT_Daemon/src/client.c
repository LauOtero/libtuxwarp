/*
 * client.c — Cliente de control `libtuxrtd` (implementa include/tuxrtd/tuxrtd.h).
 *
 * PROPÓSITO
 *   Encapsular la conversación con el daemon `tuxrtd` sobre un socket de dominio
 *   Unix: handshake de versión, adquisición/liberación de leases y consulta de
 *   estado. El cliente NO requiere privilegios; es el daemon quien los usa.
 *
 * DETERMINISMO / WCET
 *   Sin asignación dinámica: el estado vive en la estructura del llamante. Cada
 *   operación es 1 transacción (1 send + 1 recv) de tamaño fijo sobre socket
 *   local. No hay bucles de longitud variable salvo los de I/O (acotados).
 *
 * SIDE EFFECTS
 *   Abre/cierra un descriptor de socket. `disconnect` libera el lease en el
 *   daemon, de modo que, si era el último cliente, el kernel se restaura.
 */
#define _POSIX_C_SOURCE 200809L

#include "tuxrtd/tuxrtd.h"
#include "io.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

/* Rutas conocidas, en orden de preferencia. */
static const char* const k_paths[] = {
    TUXRTD_SOCKET_PATH_DEFAULT,
    TUXRTD_SOCKET_PATH_ALT,
    TUXRTD_SOCKET_PATH_USER,
};
#define TUXRTD_N_PATHS (sizeof k_paths / sizeof k_paths[0])

void tuxrtd_client_init(tuxrtd_client_t* c)
{
    if (c == NULL) {
        return;
    }
    c->fd          = -1;
    c->session     = 0u;
    c->profile     = (uint32_t)TUXRTD_PROFILE_NONE;
    c->state       = (uint32_t)TUXRTD_STATE_OFF;
    c->last_status = (int32_t)TUXRTD_OK;
}

const char* tuxrtd_default_socket(void)
{
    for (size_t i = 0u; i < TUXRTD_N_PATHS; i++) {
        if (access(k_paths[i], F_OK) == 0) {
            return k_paths[i];
        }
    }
    return NULL;
}

tuxrtd_err_t tuxrtd_connect(tuxrtd_client_t* c, const char* socket_path)
{
    if (c == NULL) {
        return TUXRTD_E_INVALID;
    }
    tuxrtd_client_init(c);

    const char* path = socket_path;
    if (path == NULL) {
        path = tuxrtd_default_socket();
    }
    if (path == NULL) {
        c->last_status = (int32_t)TUXRTD_E_IO;
        return TUXRTD_E_IO;
    }
    if (strlen(path) >= sizeof(((struct sockaddr_un*)0)->sun_path)) {
        c->last_status = (int32_t)TUXRTD_E_INVALID;
        return TUXRTD_E_INVALID;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        c->last_status = (int32_t)TUXRTD_E_IO;
        return TUXRTD_E_IO;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    (void)memcpy(addr.sun_path, path, strlen(path));

    if (connect(fd, (struct sockaddr*)&addr, sizeof addr) != 0) {
        (void)close(fd);
        c->last_status = (int32_t)TUXRTD_E_IO;
        return TUXRTD_E_IO;
    }

    c->fd = fd;
    c->last_status = (int32_t)TUXRTD_OK;
    return TUXRTD_OK;
}

/* Realiza una transacción: envía `m` y deja la respuesta en `m`. */
static tuxrtd_err_t transact(tuxrtd_client_t* c, tuxrtd_msg_t* m)
{
    if (c == NULL || m == NULL || c->fd < 0) {
        return TUXRTD_E_IO;
    }
    if (tuxrtd_io_send(c->fd, m) != 0) {
        c->last_status = (int32_t)TUXRTD_E_IO;
        return TUXRTD_E_IO;
    }
    tuxrtd_msg_t rsp;
    int eof = 0;
    if (tuxrtd_io_recv(c->fd, &rsp, &eof) != 0 || eof) {
        c->last_status = (int32_t)TUXRTD_E_IO;
        return TUXRTD_E_IO;
    }
    if (!tuxrtd_msg_valid(&rsp)) {
        c->last_status = (int32_t)TUXRTD_E_PROTO;
        return TUXRTD_E_PROTO;
    }
    *m = rsp;

    c->last_status = rsp.status;
    c->state       = rsp.state;
    if (rsp.status != (int32_t)TUXRTD_OK) {
        return (tuxrtd_err_t)rsp.status;
    }
    return TUXRTD_OK;
}

tuxrtd_err_t tuxrtd_hello(tuxrtd_client_t* c)
{
    if (c == NULL) {
        return TUXRTD_E_INVALID;
    }
    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_HELLO);
    return transact(c, &m);
}

tuxrtd_err_t tuxrtd_acquire(tuxrtd_client_t* c, const tuxrtd_request_t* req)
{
    if (c == NULL || req == NULL) {
        return TUXRTD_E_INVALID;
    }

    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_ACQUIRE);
    /* profile 0 => LOW_LATENCY (perfil por defecto razonable). */
    m.profile = (req->profile == (uint32_t)TUXRTD_PROFILE_NONE)
                    ? (uint32_t)TUXRTD_PROFILE_LOW_LATENCY : req->profile;
    m.flags   = req->flags;
    m.pid     = (int32_t)getpid();

    uint32_t n = req->n_cpus;
    if (n > (uint32_t)TUXRTD_MAX_CPUS) {
        return TUXRTD_E_INVALID;
    }
    if (req->cpus != NULL && n > 0u) {
        for (uint32_t i = 0u; i < n; i++) {
            m.cpus[i] = req->cpus[i];
        }
    }
    m.n_cpus = n;

    tuxrtd_err_t e = transact(c, &m);
    if (e == TUXRTD_OK) {
        c->session = m.session;
        c->profile = m.profile;
    }
    return e;
}

tuxrtd_err_t tuxrtd_release(tuxrtd_client_t* c)
{
    if (c == NULL) {
        return TUXRTD_E_INVALID;
    }
    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_RELEASE);
    m.session = c->session;
    tuxrtd_err_t e = transact(c, &m);
    if (e == TUXRTD_OK) {
        c->session = 0u;
        c->profile = (uint32_t)TUXRTD_PROFILE_NONE;
    }
    return e;
}

tuxrtd_err_t tuxrtd_status(tuxrtd_client_t* c, tuxrtd_status_t* out)
{
    if (c == NULL || out == NULL) {
        return TUXRTD_E_INVALID;
    }
    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_STATUS);
    tuxrtd_err_t e = transact(c, &m);
    if (e != TUXRTD_OK) {
        return e;
    }

    out->state        = m.state;
    out->profile      = m.profile;
    out->active_leases = m.seq; /* el daemon anota el nº de leases en `seq` */
    out->n_cpus       = m.n_cpus;
    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CPUS; i++) {
        out->cpus[i] = m.cpus[i];
    }
    size_t i = 0u;
    for (; i < sizeof out->summary - 1u && m.text[i] != '\0'; i++) {
        out->summary[i] = m.text[i];
    }
    out->summary[i] = '\0';
    (void)memset(m.text, 0, sizeof m.text);
    return TUXRTD_OK;
}

tuxrtd_err_t tuxrtd_shutdown(tuxrtd_client_t* c)
{
    if (c == NULL) {
        return TUXRTD_E_INVALID;
    }
    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_SHUTDOWN);
    return transact(c, &m);
}

void tuxrtd_disconnect(tuxrtd_client_t* c)
{
    if (c == NULL) {
        return;
    }
    if (c->fd >= 0) {
        /* Un RELEASE best-effort libera el lease si sigue vivo; si el daemon ya
         * limpió el lease (o no existe), el cierre del socket basta. */
        if (c->session != 0u) {
            tuxrtd_msg_t m;
            tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_RELEASE);
            m.session = c->session;
            if (tuxrtd_io_send(c->fd, &m) == 0) {
                tuxrtd_msg_t rsp;
                int eof = 0;
                (void)tuxrtd_io_recv(c->fd, &rsp, &eof);
            }
        }
        (void)close(c->fd);
        c->fd = -1;
    }
    tuxrtd_client_init(c);
}

const char* tuxrtd_strerror(tuxrtd_err_t e)
{
    switch (e) {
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
