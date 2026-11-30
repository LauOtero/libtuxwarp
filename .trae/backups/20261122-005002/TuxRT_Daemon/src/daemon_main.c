/*
 * daemon_main.c — Punto de entrada del daemon tuxrtd.
 *
 * PROPÓSITO
 *   Interpretar los argumentos de línea de órdenes, daemonizar (salvo que se
 *   pida modo primer plano) y arrancar el servidor de control.
 *
 * USO
 *   tuxrtd [--socket RUTA] [--foreground] [--verbose N] [--profile P]
 *          [--rt-cores N] [--idle-timeout S] [--version] [--help]
 *
 * DETERMINISMO / WCET
 *   Solo código de arranque; sin rutas de tiempo real. Sin asignación dinámica.
 *
 * SIDE EFFECTS
 *   Daemoniza (fork/setsid), abre syslog en segundo plano y termina por el
 *   valor devuelto por `tuxrtd_server_run`.
 */
#define _POSIX_C_SOURCE 200809L

#include "server.h"
#include "tuxrtd/log.h"
#include "tuxrtd/tuxrtd_proto.h"

#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#define TUXRTD_VERSION_STR "1.0.0"

static void usage(const char* prog)
{
    (void)fprintf(stderr,
        "tuxrtd %s - daemon de configuracion de maximo rendimiento (aislamiento de cores)\n"
        "\n"
        "Uso: %s [opciones]\n"
        "\n"
        "Opciones:\n"
        "  --socket RUTA      Ruta del socket de control (def. /run/tuxrtd.sock)\n"
        "  --foreground       No daemonizar (para systemd/launchd)\n"
        "  --verbose N        Nivel de log 0=error 1=warn 2=info 3=debug (def. 2)\n"
        "  --profile P        Perfil por defecto: low-latency|throughput (def. low-latency)\n"
        "  --rt-cores N       Nucleos fisicos a aislar (def. 2: libtuxwarp + tuxrt)\n"
        "  --idle-timeout S   Salir tras S segundos sin clientes (0 = nunca)\n"
        "  --version          Muestra la version y sale\n"
        "  --help             Muestra esta ayuda y sale\n",
        TUXRTD_VERSION_STR, prog);
}

static int daemonize(void)
{
    pid_t p = fork();
    if (p < 0) {
        return -1;
    }
    if (p > 0) {
        _exit(0); /* padre */
    }
    if (setsid() < 0) {
        return -1;
    }
    /* Segundo fork: el proceso ya no puede readquirir un terminal de control. */
    p = fork();
    if (p < 0) {
        return -1;
    }
    if (p > 0) {
        _exit(0);
    }
    (void)chdir("/");
    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        (void)dup2(fd, STDIN_FILENO);
        (void)dup2(fd, STDOUT_FILENO);
        (void)dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO) {
            (void)close(fd);
        }
    }
    return 0;
}

int main(int argc, char** argv)
{
    tuxrtd_config_t cfg;
    cfg.socket_path     = NULL;
    cfg.foreground      = 0;
    cfg.verbose         = (int)TUXRTD_LOG_INFO;
    cfg.default_profile = (uint32_t)TUXRTD_PROFILE_LOW_LATENCY;
    cfg.rt_cores        = 0u; /* 0 => discover usa TUXRTD_RT_CORES_DEFAULT (2) */
    cfg.idle_timeout_s  = 0;

    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(a, "--version") == 0) {
            (void)printf("tuxrtd %s\n", TUXRTD_VERSION_STR);
            return 0;
        } else if (strcmp(a, "--foreground") == 0 || strcmp(a, "-f") == 0) {
            cfg.foreground = 1;
        } else if (strcmp(a, "--socket") == 0 && i + 1 < argc) {
            cfg.socket_path = argv[++i];
        } else if (strcmp(a, "--verbose") == 0 && i + 1 < argc) {
            cfg.verbose = atoi(argv[++i]);
            if (cfg.verbose < 0) {
                cfg.verbose = 0;
            }
            if (cfg.verbose > (int)TUXRTD_LOG_DEBUG) {
                cfg.verbose = (int)TUXRTD_LOG_DEBUG;
            }
        } else if (strcmp(a, "--profile") == 0 && i + 1 < argc) {
            const char* p = argv[++i];
            if (strcmp(p, "low-latency") == 0 || strcmp(p, "latency") == 0) {
                cfg.default_profile = (uint32_t)TUXRTD_PROFILE_LOW_LATENCY;
            } else if (strcmp(p, "throughput") == 0) {
                cfg.default_profile = (uint32_t)TUXRTD_PROFILE_THROUGHPUT;
            } else {
                (void)fprintf(stderr, "perfil desconocido: %s\n", p);
                return 2;
            }
        } else if (strcmp(a, "--rt-cores") == 0 && i + 1 < argc) {
            int v = atoi(argv[++i]);
            if (v < 0) {
                v = 0; /* 0 => valor por defecto */
            }
            cfg.rt_cores = (uint32_t)v;
        } else if (strcmp(a, "--idle-timeout") == 0 && i + 1 < argc) {
            cfg.idle_timeout_s = atoi(argv[++i]);
        } else {
            (void)fprintf(stderr, "argumento desconocido: %s\n", a);
            usage(argv[0]);
            return 2;
        }
    }

    if (!cfg.foreground) {
        if (daemonize() != 0) {
            (void)fprintf(stderr, "no se pudo daemonizar: %s\n", "error");
            return 1;
        }
        tuxrtd_log_use_syslog(1);
        openlog("tuxrtd", LOG_PID | LOG_CONS, LOG_DAEMON);
    }

    int rc = tuxrtd_server_run(&cfg);

    if (!cfg.foreground) {
        closelog();
    }
    return rc;
}
