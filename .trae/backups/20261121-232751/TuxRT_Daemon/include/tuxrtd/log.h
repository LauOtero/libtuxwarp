/*
 * log.h — Registro estructurado mínimo del daemon tuxrtd.
 *
 * Sin asignación dinámica: escribe con una sola llamada `write(2)` a stderr
 * (o a syslog si se configura). Los mensajes se truncan a un búfer estático.
 */
#ifndef TUXRTD_LOG_H
#define TUXRTD_LOG_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TUXRTD_LOG_ERROR = 0,
    TUXRTD_LOG_WARN  = 1,
    TUXRTD_LOG_INFO  = 2,
    TUXRTD_LOG_DEBUG = 3
} tuxrtd_log_level_t;

/* Fija el nivel mínimo que se emite. */
void tuxrtd_log_set_level(tuxrtd_log_level_t level);

/* Nivel actual. */
tuxrtd_log_level_t tuxrtd_log_get_level(void);

/* Selecciona syslog (1) en lugar de stderr (0). Requiere haber llamado antes a
 * openlog por el llamante; aquí solo se conmuta el destino. */
void tuxrtd_log_use_syslog(int enable);

/* Emite un mensaje con marca de tiempo UTC y nivel. */
#if defined(__GNUC__)
void tuxrtd_logf(tuxrtd_log_level_t level, const char* fmt, ...)
    __attribute__((format(printf, 2, 3)));
#else
void tuxrtd_logf(tuxrtd_log_level_t level, const char* fmt, ...);
#endif

#define TUXRTD_LOGE(...) tuxrtd_logf(TUXRTD_LOG_ERROR, __VA_ARGS__)
#define TUXRTD_LOGW(...) tuxrtd_logf(TUXRTD_LOG_WARN,  __VA_ARGS__)
#define TUXRTD_LOGI(...) tuxrtd_logf(TUXRTD_LOG_INFO,  __VA_ARGS__)
#define TUXRTD_LOGD(...) tuxrtd_logf(TUXRTD_LOG_DEBUG, __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* TUXRTD_LOG_H */
