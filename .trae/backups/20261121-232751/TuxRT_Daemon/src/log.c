/*
 * log.c — Implementación del registro del daemon (stderr o syslog).
 *
 * Sin asignación dinámica: búferes en pila y una sola escritura por mensaje.
 * WCET: acotado por el formateo con vsnprintf sobre un búfer fijo (512 B).
 */
#define _POSIX_C_SOURCE 200809L

#include "tuxrtd/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <syslog.h>

static tuxrtd_log_level_t g_level = TUXRTD_LOG_INFO;
static int                g_use_syslog = 0;

void tuxrtd_log_set_level(tuxrtd_log_level_t level)
{
    g_level = level;
}

tuxrtd_log_level_t tuxrtd_log_get_level(void)
{
    return g_level;
}

void tuxrtd_log_use_syslog(int enable)
{
    g_use_syslog = enable ? 1 : 0;
}

void tuxrtd_logf(tuxrtd_log_level_t level, const char* fmt, ...)
{
    if ((int)level > (int)g_level) {
        return;
    }

    char body[512];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);

    if (g_use_syslog) {
        static const int prio[4] = { LOG_ERR, LOG_WARNING, LOG_INFO, LOG_DEBUG };
        int p = prio[((int)level >= 0 && (int)level < 4) ? (int)level : (int)TUXRTD_LOG_INFO];
        syslog(p, "%s", body);
        return;
    }

    static const char* tag[4] = { "ERROR", "WARN", "INFO", "DEBUG" };
    const char* t = tag[((int)level >= 0 && (int)level < 4) ? (int)level : (int)TUXRTD_LOG_INFO];

    struct timespec ts;
    (void)clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tmv;
    (void)gmtime_r(&ts.tv_sec, &tmv);
    char stamp[32];
    (void)strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%S", &tmv);

    char line[640];
    int n = snprintf(line, sizeof line, "[%s.%03ld] tuxrtd %-5s %s\n",
                     stamp, (long)(ts.tv_nsec / 1000000L), t, body);
    if (n > 0) {
        size_t len = ((size_t)n < sizeof line) ? (size_t)n : (sizeof line - 1u);
        ssize_t w = write(STDERR_FILENO, line, len);
        (void)w;
    }
}
