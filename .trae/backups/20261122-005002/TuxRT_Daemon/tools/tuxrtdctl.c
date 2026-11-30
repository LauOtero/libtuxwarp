/*
 * tuxrtdctl.c — Herramienta de control del daemon tuxrtd.
 *
 * PROPÓSITO
 *   Interfaz de línea de órdenes para operar el daemon: consultar estado, probar
 *   conectividad, mantener una configuración de máximo rendimiento mientras se
 *   ejecuta un proceso, o solicitar el apagado ordenado.
 *
 * EL MODELO DE LEASES EN LA PRÁCTICA
 *   La configuración dura mientras haya un lease vivo. Por eso no existe una
 *   orden "on" que "quede puesta": sería un lease huérfano. En su lugar:
 *     tuxrtdctl run  -- comando ...   -> activa, ejecuta el comando, y al terminar
 *                                        éste el lease se libera y el kernel se
 *                                        restaura automáticamente.
 *     tuxrtdctl hold                  -> activa y espera (SIGINT/SIGTERM para salir).
 *
 * USO
 *   tuxrtdctl status | ping | hold [opciones] | run [opciones] -- CMD [ARGS...]
 *             | shutdown | version | help
 *
 * DETERMINISMO / WCET
 *   Sin asignación dinámica en lo propio; el `exec` del comando no retorna.
 *
 * SIDE EFFECTS
 *   Ninguno local (no toca sysfs): delega todo en el daemon.
 */
#define _POSIX_C_SOURCE 200809L

#include "tuxrtd/tuxrtd.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int s)
{
    (void)s;
    g_stop = 1;
}

static void usage(const char* prog)
{
    (void)fprintf(stderr,
        "tuxrtdctl - control del daemon tuxrtd\n"
        "\n"
        "Uso:\n"
        "  %s status [--socket RUTA]                 Muestra el estado del daemon\n"
        "  %s ping   [--socket RUTA]                 Comprueba conectividad\n"
        "  %s hold   [opciones]                      Activa y espera hasta SIGINT/SIGTERM\n"
        "  %s run    [opciones] -- CMD [ARGS...]     Activa mientras corre CMD\n"
        "  %s shutdown [--socket RUTA]               Restaura y detiene el daemon (root)\n"
        "  %s version\n"
        "\n"
        "Opciones de hold/run:\n"
        "  --profile low-latency|throughput   Perfil a solicitar (def. low-latency)\n"
        "  --cpus LISTA                       CPUs dedicadas (def. auto), p.ej. 4-7 o 4,5,6,7\n"
        "  --socket RUTA                      Ruta del socket de control\n"
        "\n"
        "Nota: la configuración persiste mientras el lease esté vivo. Al terminar\n"
        "`run` (o al salir de `hold`) el lease se libera y, si era el ultimo, el\n"
        "kernel vuelve a su funcionamiento normal.\n",
        prog, prog, prog, prog, prog, prog);
}

/* Parsea una lista de CPUs "4-7" / "4,5,6,7" a out[]. Devuelve el número. */
static uint32_t parse_cpu_list(const char* s, uint32_t* out, uint32_t cap)
{
    uint32_t n = 0u;
    const char* p = s;
    while (p != NULL && *p != '\0' && n < cap) {
        while (*p == ',' || *p == ' ') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        unsigned long lo = 0ul;
        int d = 0;
        while (*p >= '0' && *p <= '9') {
            lo = lo * 10ul + (unsigned long)(*p - '0');
            p++;
            d++;
        }
        if (d == 0) {
            while (*p != '\0' && *p != ',') {
                p++;
            }
            continue;
        }
        unsigned long hi = lo;
        if (*p == '-') {
            p++;
            unsigned long v = 0ul;
            int d2 = 0;
            while (*p >= '0' && *p <= '9') {
                v = v * 10ul + (unsigned long)(*p - '0');
                p++;
                d2++;
            }
            if (d2 > 0) {
                hi = v;
            }
        }
        if (hi < lo) {
            unsigned long t = lo;
            lo = hi;
            hi = t;
        }
        if (hi > 4095ul) {
            hi = 4095ul;
        }
        for (unsigned long c = lo; c <= hi && n < cap; c++) {
            out[n++] = (uint32_t)c;
        }
    }
    return n;
}

static const char* profile_name(uint32_t p)
{
    switch (p) {
        case (uint32_t)TUXRTD_PROFILE_LOW_LATENCY: return "low-latency";
        case (uint32_t)TUXRTD_PROFILE_THROUGHPUT:  return "throughput";
        default:                                   return "none";
    }
}

static const char* state_name(uint32_t s)
{
    switch (s) {
        case (uint32_t)TUXRTD_STATE_OK:       return "OK";
        case (uint32_t)TUXRTD_STATE_DEGRADED: return "DEGRADED";
        default:                              return "OFF";
    }
}

static int cmd_status(const char* sock)
{
    tuxrtd_client_t c;
    tuxrtd_client_init(&c);
    tuxrtd_err_t e = tuxrtd_connect(&c, sock);
    if (e != TUXRTD_OK) {
        (void)fprintf(stderr, "error: %s\n", tuxrtd_strerror(e));
        return 1;
    }
    tuxrtd_status_t st;
    e = tuxrtd_status(&c, &st);
    if (e != TUXRTD_OK) {
        (void)fprintf(stderr, "error: %s\n", tuxrtd_strerror(e));
        tuxrtd_disconnect(&c);
        return 1;
    }
    (void)printf("estado      : %s\n", state_name(st.state));
    (void)printf("perfil      : %s\n", profile_name(st.profile));
    (void)printf("leases      : %u\n", (unsigned)st.active_leases);
    (void)printf("cpus        : %u", (unsigned)st.n_cpus);
    for (uint32_t i = 0u; i < st.n_cpus; i++) {
        (void)printf("%s%u", (i == 0u) ? " " : ",", (unsigned)st.cpus[i]);
    }
    (void)printf("\n");
    (void)printf("detalle     : %s\n", st.summary);
    tuxrtd_disconnect(&c);
    return 0;
}

static int cmd_ping(const char* sock)
{
    tuxrtd_client_t c;
    tuxrtd_client_init(&c);
    tuxrtd_err_t e = tuxrtd_connect(&c, sock);
    if (e != TUXRTD_OK) {
        (void)fprintf(stderr, "error: %s\n", tuxrtd_strerror(e));
        return 1;
    }
    e = tuxrtd_hello(&c);
    (void)printf("%s\n", (e == TUXRTD_OK) ? "pong" : tuxrtd_strerror(e));
    tuxrtd_disconnect(&c);
    return (e == TUXRTD_OK) ? 0 : 1;
}

static int cmd_shutdown(const char* sock)
{
    tuxrtd_client_t c;
    tuxrtd_client_init(&c);
    tuxrtd_err_t e = tuxrtd_connect(&c, sock);
    if (e != TUXRTD_OK) {
        (void)fprintf(stderr, "error: %s\n", tuxrtd_strerror(e));
        return 1;
    }
    e = tuxrtd_shutdown(&c);
    if (e != TUXRTD_OK) {
        (void)fprintf(stderr, "error: %s\n", tuxrtd_strerror(e));
        tuxrtd_disconnect(&c);
        return 1;
    }
    (void)printf("shutdown aceptado; el daemon restaura el kernel y termina\n");
    tuxrtd_disconnect(&c);
    return 0;
}

static int do_acquire(const char* sock, uint32_t profile,
                      const uint32_t* cpus, uint32_t ncpus,
                      tuxrtd_client_t* c)
{
    tuxrtd_client_init(c);
    tuxrtd_err_t e = tuxrtd_connect(c, sock);
    if (e != TUXRTD_OK) {
        (void)fprintf(stderr, "error: %s\n", tuxrtd_strerror(e));
        return 1;
    }
    tuxrtd_request_t req;
    req.profile = profile;
    req.flags   = TUXRTD_FLAG_NONE;
    req.cpus    = (ncpus > 0u) ? cpus : NULL;
    req.n_cpus  = ncpus;
    e = tuxrtd_acquire(c, &req);
    if (e != TUXRTD_OK) {
        (void)fprintf(stderr, "error al adquirir: %s\n", tuxrtd_strerror(e));
        tuxrtd_disconnect(c);
        return 1;
    }
    (void)printf("lease %u activo (perfil=%s, estado=%s)\n",
                 (unsigned)c->session, profile_name(c->profile),
                 state_name(c->state));
    return 0;
}

static int cmd_hold(const char* sock, uint32_t profile,
                    const uint32_t* cpus, uint32_t ncpus)
{
    tuxrtd_client_t c;
    if (do_acquire(sock, profile, cpus, ncpus, &c) != 0) {
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    (void)printf("manteniendo configuracion; Ctrl-C para restaurar...\n");
    struct timespec ts;
    ts.tv_sec  = 0;
    ts.tv_nsec = 200000000L; /* 200 ms */
    while (!g_stop) {
        (void)nanosleep(&ts, NULL);
    }
    tuxrtd_release(&c);
    tuxrtd_disconnect(&c);
    (void)printf("configuracion liberada\n");
    return 0;
}

static int cmd_run(const char* sock, uint32_t profile,
                   const uint32_t* cpus, uint32_t ncpus,
                   int cmd_argc, char** cmd_argv)
{
    if (cmd_argc <= 0) {
        (void)fprintf(stderr, "run: falta el comando tras '--'\n");
        return 2;
    }
    tuxrtd_client_t c;
    if (do_acquire(sock, profile, cpus, ncpus, &c) != 0) {
        return 1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        (void)fprintf(stderr, "fork: %s\n", strerror(errno));
        tuxrtd_disconnect(&c);
        return 1;
    }
    if (pid == 0) {
        /* Hijo: cierra el socket del lease y ejecuta el comando. */
        (void)close(c.fd);
        execvp(cmd_argv[0], cmd_argv);
        (void)fprintf(stderr, "execvp(%s): %s\n", cmd_argv[0], strerror(errno));
        _exit(127);
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    int status = 0;
    while (!g_stop) {
        pid_t r = waitpid(pid, &status, 0);
        if (r == pid) {
            break;
        }
        if (r < 0 && errno != EINTR) {
            break;
        }
    }

    /* El comando terminó (o recibimos señal): liberar lease y restaurar. */
    tuxrtd_release(&c);
    tuxrtd_disconnect(&c);
    (void)printf("comando finalizado; kernel restaurado\n");

    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return 1;
}

int main(int argc, char** argv)
{
    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }

    const char* cmd = argv[1];
    const char* sock = NULL;
    uint32_t profile = (uint32_t)TUXRTD_PROFILE_LOW_LATENCY;
    uint32_t cpus[TUXRTD_MAX_CPUS];
    uint32_t ncpus = 0u;

    int i = 2;
    char** cmd_argv = NULL;
    int cmd_argc = 0;
    for (; i < argc; i++) {
        const char* a = argv[i];
        if (strcmp(a, "--") == 0) {
            cmd_argv = &argv[i + 1];
            cmd_argc = argc - (i + 1);
            break;
        } else if (strcmp(a, "--socket") == 0 && i + 1 < argc) {
            sock = argv[++i];
        } else if (strcmp(a, "--profile") == 0 && i + 1 < argc) {
            const char* p = argv[++i];
            if (strcmp(p, "low-latency") == 0 || strcmp(p, "latency") == 0) {
                profile = (uint32_t)TUXRTD_PROFILE_LOW_LATENCY;
            } else if (strcmp(p, "throughput") == 0) {
                profile = (uint32_t)TUXRTD_PROFILE_THROUGHPUT;
            } else {
                (void)fprintf(stderr, "perfil desconocido: %s\n", p);
                return 2;
            }
        } else if (strcmp(a, "--cpus") == 0 && i + 1 < argc) {
            ncpus = parse_cpu_list(argv[++i], cpus, (uint32_t)TUXRTD_MAX_CPUS);
        } else {
            (void)fprintf(stderr, "argumento desconocido: %s\n", a);
            usage(argv[0]);
            return 2;
        }
    }

    if (strcmp(cmd, "status") == 0) {
        return cmd_status(sock);
    }
    if (strcmp(cmd, "ping") == 0) {
        return cmd_ping(sock);
    }
    if (strcmp(cmd, "shutdown") == 0) {
        return cmd_shutdown(sock);
    }
    if (strcmp(cmd, "version") == 0) {
        (void)printf("tuxrtdctl 1.0.0 (protocolo v%u)\n", (unsigned)TUXRTD_PROTO_VERSION);
        return 0;
    }
    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0) {
        usage(argv[0]);
        return 0;
    }
    if (strcmp(cmd, "hold") == 0) {
        return cmd_hold(sock, profile, cpus, ncpus);
    }
    if (strcmp(cmd, "run") == 0) {
        return cmd_run(sock, profile, cpus, ncpus, cmd_argc, cmd_argv);
    }

    (void)fprintf(stderr, "comando desconocido: %s\n", cmd);
    usage(argv[0]);
    return 2;
}
