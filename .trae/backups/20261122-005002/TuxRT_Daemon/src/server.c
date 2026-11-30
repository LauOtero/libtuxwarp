/*
 * server.c — Servidor de control del daemon tuxrtd (socket de dominio Unix).
 *
 * PROPÓSITO
 *   Implementar el bucle de eventos que atiende a los clientes, mantiene el
 *   registro de leases y aplica/revierte la configuración del kernel. El modelo
 *   clave es la AUTO-RESTAURACIÓN: mientras exista al menos un lease activo, la
 *   configuración permanece; cuando el último cliente se desconecta (incluso por
 *   muerte anormal: el cierre del socket lo detecta `poll`), el daemon restaura
 *   el kernel a su estado normal.
 *
 * DISEÑO
 *   Un único hilo con `poll(2)` sobre el socket de escucha y todas las
 *   conexiones. Sockets en modo NO bloqueante con búfer de lectura por conexión
 *   (framing de tamaño fijo), de modo que un cliente que se atasca no puede
 *   bloquear al resto. Las credenciales (UID/PID) se obtienen del kernel
 *   (SO_PEERCRED / LOCAL_PEERPID), nunca de campos del mensaje.
 *
 * DETERMINISMO / WCET
 *   Sin asignación dinámica: todas las tablas son de tamaño fijo. El bucle
 *   acota sus operaciones a O(TUXRTD_MAX_CLIENTS + 1) descriptores. No es una
 *   ruta de tiempo real estricta (es un plano de configuración), pero su
 *   operación no bloquea nunca en un cliente (sin esperas no acotadas).
 *
 * SIDE EFFECTS
 *   Crea/elimina el socket de control y delega en el backend las escrituras en
 *   sysfs/procfs. Al salir (señal, SHUTDOWN o timeout de inactividad) restaura.
 */
#if defined(__linux__)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1 /* struct ucred, SO_PEERCRED (glibc) */
#endif
#endif
#define _POSIX_C_SOURCE 200809L

#include "server.h"

#include "backend.h"
#include "discover.h"
#include "tuxrtd/log.h"
#include "profile.h"
#include "registry.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/socket.h> /* SO_PEERCRED */
#endif
#if defined(__APPLE__)
#include <sys/un.h>     /* SOL_LOCAL, LOCAL_PEERPID */
#endif

#define TUXRTD_MSG_SIZE ((size_t)sizeof(tuxrtd_msg_t))

/* -------------------------------------------------------------------------- */
/* Estado global del servidor                                                  */
/* -------------------------------------------------------------------------- */
static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

typedef struct {
    int           fd;                        /* -1 = libre */
    int32_t       pid;                       /* PID del peer (kernel) */
    uid_t         uid;                       /* UID del peer (kernel) */
    size_t        rgot;                      /* bytes acumulados del mensaje */
    unsigned char rbuf[TUXRTD_MSG_SIZE];     /* búfer de framing */
} tuxrtd_conn_t;

static tuxrtd_conn_t    g_conns[TUXRTD_MAX_CLIENTS];
static tuxrtd_registry_t g_reg;

/* Perfil por defecto del daemon (opción `--profile`). Se aplica cuando el
 * cliente no especifica uno (`profile == TUXRTD_PROFILE_NONE`). Se fija una
 * única vez en `tuxrtd_server_run()`; lectura O(1) en el plano de configuración
 * (no es una ruta de tiempo real estricta). */
static uint32_t          g_default_profile = (uint32_t)TUXRTD_PROFILE_LOW_LATENCY;

/* Número de núcleos físicos a aislar (opción `--rt-cores`). 0 => valor por
 * defecto (TUXRTD_RT_CORES_DEFAULT, 2: uno para libtuxwarp y otro para tuxrt).
 * Se fija una única vez en `tuxrtd_server_run()`; lectura O(1). */
static uint32_t          g_rt_cores = 0u;

/* -------------------------------------------------------------------------- */
/* Utilidades                                                                  */
/* -------------------------------------------------------------------------- */
static int set_nonblock(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) {
        return -1;
    }
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static int conn_alloc(void)
{
    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CLIENTS; i++) {
        if (g_conns[i].fd < 0) {
            return (int)i;
        }
    }
    return -1;
}

/* Credenciales del peer obtenidas del kernel. Best-effort. */
static void get_peer(int fd, int32_t* pid, uid_t* uid)
{
    if (pid != NULL) {
        *pid = 0;
    }
    if (uid != NULL) {
        *uid = (uid_t)0;
    }
#if defined(__linux__)
    struct ucred cr;
    socklen_t l = sizeof cr;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &l) == 0) {
        if (pid != NULL) {
            *pid = (int32_t)cr.pid;
        }
        if (uid != NULL) {
            *uid = cr.uid;
        }
    }
#elif defined(__APPLE__)
    pid_t p = 0;
    socklen_t l = sizeof p;
    if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &p, &l) == 0 && pid != NULL) {
        *pid = (int32_t)p;
    }
    uid_t u;
    gid_t g;
    if (getpeereid(fd, &u, &g) == 0 && uid != NULL) {
        *uid = u;
    }
#else
    (void)fd;
#endif
}

/* -------------------------------------------------------------------------- */
/* Envío no bloqueante acotado                                                 */
/* -------------------------------------------------------------------------- */
/* Escribe `len` bytes aceptando EAGAIN con reintentos acotados por poll(). */
static int send_all(int fd, const void* buf, size_t len)
{
    const unsigned char* p = (const unsigned char*)buf;
    size_t off = 0u;
    int retries = 0;

    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n > 0) {
            off += (size_t)n;
            retries = 0;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (retries++ > 8) {
                return -1;
            }
            struct pollfd pf;
            pf.fd = fd;
            pf.events = POLLOUT;
            pf.revents = 0;
            (void)poll(&pf, 1, 200);
            continue;
        }
        return -1;
    }
    return 0;
}

static int send_msg(int fd, const tuxrtd_msg_t* m)
{
    return send_all(fd, m, TUXRTD_MSG_SIZE);
}

/* Prepara una respuesta de error con el status dado. */
static void make_error(tuxrtd_msg_t* m, int32_t status, const char* text)
{
    tuxrtd_msg_init(m, (uint16_t)TUXRTD_RSP_ERROR);
    m->status = status;
    tuxrtd_msg_set_text(m, text);
}

/* -------------------------------------------------------------------------- */
/* Reconciliación del estado del sistema a partir de los leases vivos          */
/* -------------------------------------------------------------------------- */
static void reconcile(void)
{
    if (tuxrtd_registry_active(&g_reg) == 0u) {
        if (tuxrtd_backend_is_active()) {
            tuxrtd_apply_result_t res;
            (void)tuxrtd_backend_restore(&res);
            TUXRTD_LOGI("sin leases: kernel restaurado (%s)", res.detail);
        }
        g_reg.state   = (uint32_t)TUXRTD_STATE_OFF;
        g_reg.profile = (uint32_t)TUXRTD_PROFILE_NONE;
        g_reg.n_cpus  = 0u;
        (void)snprintf(g_reg.detail, sizeof g_reg.detail, "kernel normal");
        return;
    }

    uint32_t prof = tuxrtd_registry_dominant_profile(&g_reg);
    uint32_t cpus[TUXRTD_MAX_CPUS];
    uint32_t nc = tuxrtd_registry_union_cpus(&g_reg, cpus, (uint32_t)TUXRTD_MAX_CPUS);

    tuxrtd_plan_t plan;
    char why[TUXRTD_TEXT_LEN];
    tuxrtd_err_t e = tuxrtd_plan_build(&plan, prof,
                                       (nc > 0u) ? cpus : NULL, nc,
                                       g_rt_cores,
                                       why, sizeof why);
    if (e != TUXRTD_OK) {
        g_reg.state = (uint32_t)TUXRTD_STATE_DEGRADED;
        (void)snprintf(g_reg.detail, sizeof g_reg.detail,
                       "plan invalido: %.100s", why);
        TUXRTD_LOGW("plan invalido: %s", why);
        return;
    }

    tuxrtd_apply_result_t res;
    if (tuxrtd_backend_apply(&plan, &res) != TUXRTD_OK) {
        g_reg.state = (uint32_t)TUXRTD_STATE_DEGRADED;
        (void)snprintf(g_reg.detail, sizeof g_reg.detail, "apply fallo");
        return;
    }

    g_reg.state   = res.state;
    g_reg.profile = prof;
    g_reg.n_cpus  = plan.n_cpus;
    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CPUS; i++) {
        g_reg.cpus[i] = (i < plan.n_cpus) ? plan.cpus[i] : 0u;
    }
    (void)snprintf(g_reg.detail, sizeof g_reg.detail, "%s", res.detail);
}

/* -------------------------------------------------------------------------- */
/* Manejo de un mensaje completo                                               */
/* -------------------------------------------------------------------------- */
static void handle_msg(tuxrtd_conn_t* cn, const tuxrtd_msg_t* in, int* stop)
{
    tuxrtd_msg_t out;

    if (!tuxrtd_msg_valid(in)) {
        make_error(&out, (int32_t)TUXRTD_E_PROTO, "cabecera de mensaje invalida");
        (void)send_msg(cn->fd, &out);
        return;
    }

    switch ((tuxrtd_cmd_t)in->cmd) {
        case TUXRTD_CMD_HELLO: {
            tuxrtd_msg_init(&out, (uint16_t)TUXRTD_RSP_OK);
            out.state = g_reg.state;
            (void)send_msg(cn->fd, &out);
            break;
        }

        case TUXRTD_CMD_ACQUIRE: {
            uint32_t prof = in->profile;
            if (prof == (uint32_t)TUXRTD_PROFILE_NONE) {
                prof = g_default_profile; /* perfil por defecto del daemon */
            }
            if (prof != (uint32_t)TUXRTD_PROFILE_LOW_LATENCY &&
                prof != (uint32_t)TUXRTD_PROFILE_THROUGHPUT) {
                make_error(&out, (int32_t)TUXRTD_E_INVALID, "perfil invalido");
                (void)send_msg(cn->fd, &out);
                break;
            }

            /* Un lease por conexión: si ya existe, se actualiza. */
            tuxrtd_lease_t* existing = tuxrtd_registry_find(&g_reg, cn->fd);
            if (existing != NULL) {
                (void)tuxrtd_registry_remove(&g_reg, cn->fd);
            }

            uint32_t sid = tuxrtd_registry_add(&g_reg, cn->fd, cn->pid, prof,
                                               in->cpus, in->n_cpus);
            if (sid == 0u) {
                make_error(&out, (int32_t)TUXRTD_E_BUSY,
                           "tabla de leases llena");
                (void)send_msg(cn->fd, &out);
                break;
            }

            reconcile();

            tuxrtd_msg_init(&out, (uint16_t)TUXRTD_RSP_OK);
            out.session = sid;
            out.profile = g_reg.profile;
            out.state   = g_reg.state;
            out.n_cpus  = g_reg.n_cpus;
            for (uint32_t i = 0u; i < g_reg.n_cpus; i++) {
                out.cpus[i] = g_reg.cpus[i];
            }
            tuxrtd_msg_set_text(&out, g_reg.detail);
            TUXRTD_LOGI("acquire: fd=%d pid=%d perfil=%u session=%u estado=%u",
                        cn->fd, (int)cn->pid, (unsigned)prof, (unsigned)sid,
                        (unsigned)g_reg.state);
            (void)send_msg(cn->fd, &out);
            break;
        }

        case TUXRTD_CMD_RELEASE: {
            if (tuxrtd_registry_remove(&g_reg, cn->fd) == 0) {
                /* No había lease: se acepta como no-op idempotente. */
            }
            reconcile();
            tuxrtd_msg_init(&out, (uint16_t)TUXRTD_RSP_OK);
            out.state = g_reg.state;
            (void)send_msg(cn->fd, &out);
            TUXRTD_LOGI("release: fd=%d leases=%u estado=%u", cn->fd,
                        (unsigned)tuxrtd_registry_active(&g_reg),
                        (unsigned)g_reg.state);
            break;
        }

        case TUXRTD_CMD_STATUS: {
            tuxrtd_msg_init(&out, (uint16_t)TUXRTD_RSP_STATUS);
            out.state   = g_reg.state;
            out.profile = g_reg.profile;
            out.seq     = tuxrtd_registry_active(&g_reg); /* nº de leases */
            out.n_cpus  = g_reg.n_cpus;
            for (uint32_t i = 0u; i < g_reg.n_cpus; i++) {
                out.cpus[i] = g_reg.cpus[i];
            }
            tuxrtd_msg_set_text(&out, g_reg.detail);
            (void)send_msg(cn->fd, &out);
            break;
        }

        case TUXRTD_CMD_PING: {
            tuxrtd_msg_init(&out, (uint16_t)TUXRTD_RSP_OK);
            (void)send_msg(cn->fd, &out);
            break;
        }

        case TUXRTD_CMD_SHUTDOWN: {
            if (cn->uid != (uid_t)0) {
                make_error(&out, (int32_t)TUXRTD_E_PERM,
                           "solo root puede ordenar SHUTDOWN");
                (void)send_msg(cn->fd, &out);
                break;
            }
            tuxrtd_msg_init(&out, (uint16_t)TUXRTD_RSP_OK);
            (void)send_msg(cn->fd, &out);
            TUXRTD_LOGI("shutdown solicitado por fd=%d", cn->fd);
            *stop = 1;
            break;
        }

        default: {
            make_error(&out, (int32_t)TUXRTD_E_PROTO, "comando desconocido");
            (void)send_msg(cn->fd, &out);
            break;
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Creación del socket de escucha                                             */
/* -------------------------------------------------------------------------- */
static int make_listen_socket(const char* path)
{
    if (strlen(path) >= sizeof(((struct sockaddr_un*)0)->sun_path)) {
        TUXRTD_LOGE("ruta de socket demasiado larga: %s", path);
        return -1;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        TUXRTD_LOGE("socket(): %s", strerror(errno));
        return -1;
    }

    (void)unlink(path); /* limpia un socket obsoleto */

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    (void)memcpy(addr.sun_path, path, strlen(path));

    if (bind(fd, (struct sockaddr*)&addr, sizeof addr) != 0) {
        TUXRTD_LOGW("bind(%s): %s", path, strerror(errno));
        (void)close(fd);
        return -1;
    }
    (void)chmod(path, 0660);

    if (listen(fd, (int)TUXRTD_MAX_CLIENTS) != 0) {
        TUXRTD_LOGE("listen(): %s", strerror(errno));
        (void)close(fd);
        (void)unlink(path);
        return -1;
    }
    if (set_nonblock(fd) != 0) {
        (void)close(fd);
        (void)unlink(path);
        return -1;
    }
    return fd;
}

/* -------------------------------------------------------------------------- */
/* Bucle principal                                                             */
/* -------------------------------------------------------------------------- */
int tuxrtd_server_run(const tuxrtd_config_t* cfg)
{
    if (cfg == NULL) {
        return 1;
    }

    tuxrtd_log_set_level((tuxrtd_log_level_t)cfg->verbose);
    tuxrtd_registry_init(&g_reg);

    /* Perfil por defecto (`--profile`): se normaliza a LOW_LATENCY si el valor
     * recibido no es uno de los perfiles válidos. */
    g_default_profile = (cfg->default_profile == (uint32_t)TUXRTD_PROFILE_THROUGHPUT)
                            ? (uint32_t)TUXRTD_PROFILE_THROUGHPUT
                            : (uint32_t)TUXRTD_PROFILE_LOW_LATENCY;

    /* Núcleos físicos a aislar (`--rt-cores`). 0 lo resuelve `discover` con el
     * valor por defecto, de modo que el daemon se adapta al nº de cores. */
    g_rt_cores = cfg->rt_cores;

    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CLIENTS; i++) {
        g_conns[i].fd = -1;
        g_conns[i].rgot = 0u;
        g_conns[i].pid = 0;
        g_conns[i].uid = 0;
    }

    /* Señales: parada limpia y sin muerte por SIGPIPE. */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    /* Elección de la ruta del socket. */
    const char* candidates[3];
    uint32_t ncand = 0u;
    if (cfg->socket_path != NULL) {
        candidates[ncand++] = cfg->socket_path;
    } else {
        candidates[ncand++] = TUXRTD_SOCKET_PATH_DEFAULT;
        candidates[ncand++] = TUXRTD_SOCKET_PATH_ALT;
        candidates[ncand++] = TUXRTD_SOCKET_PATH_USER;
    }

    int lfd = -1;
    const char* lpath = NULL;
    for (uint32_t i = 0u; i < ncand; i++) {
        lfd = make_listen_socket(candidates[i]);
        if (lfd >= 0) {
            lpath = candidates[i];
            break;
        }
    }
    if (lfd < 0) {
        TUXRTD_LOGE("no se pudo crear el socket de control");
        return 1;
    }

    TUXRTD_LOGI("tuxrtd iniciado (backend=%s, socket=%s)",
                tuxrtd_backend_name(), lpath);

    int rc = 0;
    int idle_s = 0;
    int stop = 0;

    while (!g_stop && !stop) {
        struct pollfd pfd[TUXRTD_MAX_CLIENTS + 1u];
        int         map[TUXRTD_MAX_CLIENTS + 1u]; /* índice de conexión o -1 */

        pfd[0].fd = lfd;
        pfd[0].events = POLLIN;
        pfd[0].revents = 0;
        map[0] = -1;
        nfds_t np = 1u;

        for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CLIENTS; i++) {
            if (g_conns[i].fd >= 0) {
                pfd[np].fd = g_conns[i].fd;
                pfd[np].events = POLLIN;
                pfd[np].revents = 0;
                map[np] = (int)i;
                np++;
            }
        }

        int pr = poll(pfd, np, 1000);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            TUXRTD_LOGE("poll(): %s", strerror(errno));
            rc = 1;
            break;
        }

        /* Aceptación de nuevas conexiones (drenar el backlog). */
        if (pfd[0].revents & POLLIN) {
            for (;;) {
                int cfd = accept(lfd, NULL, NULL);
                if (cfd < 0) {
                    break; /* EAGAIN o error: se reintenta en el próximo poll */
                }
                if (set_nonblock(cfd) != 0) {
                    (void)close(cfd);
                    continue;
                }
                (void)fcntl(cfd, F_SETFD, FD_CLOEXEC);
                int idx = conn_alloc();
                if (idx < 0) {
                    TUXRTD_LOGW("demasiadas conexiones: rechazada");
                    (void)close(cfd);
                    continue;
                }
                g_conns[idx].fd = cfd;
                g_conns[idx].rgot = 0u;
                uid_t uid = 0;
                int32_t pid = 0;
                get_peer(cfd, &pid, &uid);
                g_conns[idx].pid = pid;
                g_conns[idx].uid = uid;
                TUXRTD_LOGD("conexion aceptada: fd=%d pid=%d", cfd, (int)pid);
            }
        }

        /* Atención a las conexiones con eventos. */
        for (nfds_t k = 1u; k < np; k++) {
            int idx = map[k];
            if (idx < 0) {
                continue;
            }
            tuxrtd_conn_t* cn = &g_conns[idx];

            if (pfd[k].revents & (POLLERR | POLLNVAL)) {
                int fd = cn->fd;
                (void)tuxrtd_registry_remove(&g_reg, fd);
                (void)close(fd);
                cn->fd = -1;
                cn->rgot = 0u;
                reconcile();
                continue;
            }

            if (pfd[k].revents & POLLIN) {
                for (;;) {
                    ssize_t n = read(cn->fd, cn->rbuf + cn->rgot,
                                     TUXRTD_MSG_SIZE - cn->rgot);
                    if (n > 0) {
                        cn->rgot += (size_t)n;
                        if (cn->rgot == TUXRTD_MSG_SIZE) {
                            tuxrtd_msg_t m;
                            (void)memcpy(&m, cn->rbuf, TUXRTD_MSG_SIZE);
                            cn->rgot = 0u;
                            handle_msg(cn, &m, &stop);
                        }
                        continue;
                    }
                    if (n == 0) {
                        /* EOF: cierre del peer -> liberar lease y reconciliar. */
                        int fd = cn->fd;
                        (void)tuxrtd_registry_remove(&g_reg, fd);
                        (void)close(fd);
                        cn->fd = -1;
                        cn->rgot = 0u;
                        reconcile();
                        break;
                    }
                    /* n < 0 */
                    if (errno == EINTR) {
                        continue;
                    }
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    }
                    int fd = cn->fd;
                    (void)tuxrtd_registry_remove(&g_reg, fd);
                    (void)close(fd);
                    cn->fd = -1;
                    cn->rgot = 0u;
                    reconcile();
                    break;
                }
            }
        }

        /* Timeout de inactividad opcional: sin clientes y sin leases. */
        if (cfg->idle_timeout_s > 0 && !stop) {
            int any = 0;
            for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CLIENTS; i++) {
                if (g_conns[i].fd >= 0) {
                    any = 1;
                    break;
                }
            }
            if (!any && tuxrtd_registry_active(&g_reg) == 0u) {
                idle_s++;
                if (idle_s >= cfg->idle_timeout_s) {
                    TUXRTD_LOGI("timeout de inactividad: saliendo");
                    break;
                }
            } else {
                idle_s = 0;
            }
        }
    }

    /* Cierre ordenado: restaurar y limpiar. */
    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CLIENTS; i++) {
        if (g_conns[i].fd >= 0) {
            (void)close(g_conns[i].fd);
            g_conns[i].fd = -1;
        }
    }
    if (tuxrtd_backend_is_active()) {
        tuxrtd_apply_result_t res;
        (void)tuxrtd_backend_restore(&res);
    }
    (void)close(lfd);
    if (lpath != NULL) {
        (void)unlink(lpath);
    }
    TUXRTD_LOGI("tuxrtd detenido");
    return rc;
}
