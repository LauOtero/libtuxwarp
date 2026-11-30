/*
 * tuxrtd_proto.h — Protocolo de control tuxrtd <-> clientes (ABI fija, C11).
 *
 * PROPÓSITO
 *   Definir el contrato binario estable entre el daemon `tuxrtd` y cualquier
 *   consumidor (libtuxwarp, wrappers, herramientas de operador). El mensaje es
 *   un POD de tamaño FIJO: el *framing* sobre SOCK_STREAM consiste en un único
 *   `write`/`read` de exactamente sizeof(tuxrtd_msg_t) bytes, lo que elimina
 *   ambigüedades de longitud y hace el parseo O(1) y sin asignaciones.
 *
 * DISEÑO
 *   - Sin punteros: el mensaje es copiable por valor y seguro entre espacios de
 *     direcciones (el daemon nunca confía en punteros del cliente).
 *   - `magic` + `version` permiten rechazar mensajes de otra versión o basura.
 *   - El cliente NO envía su PID como autoridad: el daemon usa las credenciales
 *     del socket (SO_PEERCRED / LOCAL_PEERPID) y solo acepta `pid` como dato
 *     informativo de diagnóstico.
 *
 * DETERMINISMO / WCET
 *   Ninguna operación del protocolo asigna memoria ni recorre bucles de longitud
 *   variable. El coste de codificar/validar es O(1) (campos fijos, 1 comparación
 *   de magic y 1 de versión). El coste de I/O es 1 recv() y 1 send() por
 *   transacción sobre socket de dominio Unix local.
 *
 * COMPATIBILIDAD
 *   libtuxwarp es autocontenida y NO enlaza con libtuxrtd, por lo que este
 *   archivo es una REPLICA EXACTA de
 *   `TuxRT_Daemon/include/tuxrtd/tuxrtd_proto.h`. AMBAS copias deben compartir
 *   `TUXRTD_PROTO_VERSION`: al añadir comandos o campos, incremente la versión
 *   en el proyecto del daemon y actualice las dos copias.
 */
#ifndef TUXRTD_TUXRTD_PROTO_H
#define TUXRTD_TUXRTD_PROTO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------- */
/* Constantes del protocolo                                                    */
/* -------------------------------------------------------------------------- */

/* 'T''X''R''D' en orden little-endian (0x44 0x52 0x58 0x54). */
#define TUXRTD_PROTO_MAGIC    0x54585244u
/* Versión del protocolo en esquema MAYOR.MENOR empaquetado en 16 bits:
 *   (MAYOR << 8) | MENOR.
 * Renumerada de "v2" (entero simple) a "v0.2" (MAYOR=0, MENOR=2); el valor de
 * wire sigue siendo 0x0002, por lo que la compatibilidad binaria se conserva.
 *
 * v0.2: broker de núcleos. Añade los comandos QUERY (núcleos libres) y COREINFO
 * (detalle de un núcleo) y las banderas/estados por núcleo. El POD conserva su
 * tamaño fijo (680 B): la información de dueño/núcleo se transporta en campos
 * existentes reutilizados con semántica documentada (ver §COREINFO abajo). */
#define TUXRTD_PROTO_VERSION_MAJOR 0u
#define TUXRTD_PROTO_VERSION_MINOR 2u
#define TUXRTD_PROTO_VERSION \
    ((uint16_t)((TUXRTD_PROTO_VERSION_MAJOR << 8u) | TUXRTD_PROTO_VERSION_MINOR))

/* Ruta por defecto del socket de control. El daemon publica en la primera que
 * pueda; los clientes prueban en orden. */
#define TUXRTD_SOCKET_PATH_DEFAULT "/run/tuxrtd.sock"
#define TUXRTD_SOCKET_PATH_ALT     "/var/run/tuxrtd.sock"
#define TUXRTD_SOCKET_PATH_USER    "/tmp/tuxrtd.sock"

/* Capacidad máxima de CPUs representable en un mensaje y longitud del texto
 * de diagnóstico. Dimensionados para cubrir cualquier SBC/x86 actual (≤128
 * CPUs lógicas) sin crecer el mensaje más allá de ~700 B. */
#define TUXRTD_MAX_CPUS   128u
#define TUXRTD_TEXT_LEN   128u

/* v0.2 — longitud máxima (sin NUL) del NOMBRE DE APLICACIÓN que un cliente puede
 * adjuntar al solicitar un lease. Viaja en el campo `text` de ACQUIRE y el
 * daemon lo copia al registro truncándolo a esta cota. Permite saber qué
 * aplicación (libtuxwarp, tuxrt, ...) es dueña de cada núcleo. */
#define TUXRTD_APP_NAME_LEN 64u

/* -------------------------------------------------------------------------- */
/* Comandos y respuestas                                                       */
/* -------------------------------------------------------------------------- */
typedef enum {
    TUXRTD_CMD_HELLO    = 1,  /* handshake: verifica versión, no cambia estado */
    TUXRTD_CMD_ACQUIRE  = 2,  /* crear un lease de perfil (activa configuración) */
    TUXRTD_CMD_RELEASE  = 3,  /* liberar el lease de esta conexión */
    TUXRTD_CMD_STATUS   = 4,  /* consultar estado agregado del daemon */
    TUXRTD_CMD_PING     = 5,  /* liveness, sin efectos */
    TUXRTD_CMD_SHUTDOWN = 6,  /* orden administrativa: restaurar y salir */
    TUXRTD_CMD_QUERY    = 7,  /* v0.2: núcleos libres + resumen del broker */
    TUXRTD_CMD_COREINFO = 8,  /* v0.2: detalle de un núcleo (uso, dueño, config, topología) */

    TUXRTD_RSP_OK       = 128, /* operación completada (status = 0) */
    TUXRTD_RSP_ERROR    = 129, /* operación fallida (status = tuxrtd_err_t) */
    TUXRTD_RSP_STATUS   = 130, /* respuesta a STATUS (text = resumen legible) */
    TUXRTD_RSP_CORES    = 131, /* v0.2: respuesta a QUERY (cpus[] = núcleos libres) */
} tuxrtd_cmd_t;

/* -------------------------------------------------------------------------- */
/* Perfiles de configuración                                                   */
/* -------------------------------------------------------------------------- */
typedef enum {
    TUXRTD_PROFILE_NONE        = 0, /* sin cambios: kernel en estado normal */
    TUXRTD_PROFILE_LOW_LATENCY = 1, /* latencia mínima: cpuset aislado + IRQ + governor + C-states + mlock */
    TUXRTD_PROFILE_THROUGHPUT  = 2, /* máximo caudal: cpuset aislado + IRQ, sin forzar latencia */
} tuxrtd_profile_t;

/* Estado de aplicación reportado por el daemon. */
typedef enum {
    TUXRTD_STATE_OFF      = 0, /* ninguna configuración activa (kernel normal) */
    TUXRTD_STATE_OK       = 1, /* configuración aplicada en su máximo disponible */
    TUXRTD_STATE_DEGRADED = 2, /* aplicada parcialmente (faltan permisos/features) */
} tuxrtd_state_t;

/* v0.2 — Estado de uso de un NÚCLEO, reportado por COREINFO (campo `state`).
 * Es deliberadamente distinto de `tuxrtd_state_t` (estado agregado del sistema). */
typedef enum {
    TUXRTD_CORE_FREE          = 0, /* núcleo disponible (ni aislado ni reservado) */
    TUXRTD_CORE_USED          = 1, /* reservado por un lease (hay dueño) */
    TUXRTD_CORE_HOUSEKEEPING  = 2, /* nunca aislable: periféricos/IRQ (incluye core0) */
} tuxrtd_core_state_t;

/* Códigos de error del protocolo (caben en `int32_t status`). */
typedef enum {
    TUXRTD_OK         = 0,
    TUXRTD_E_PROTO    = -1,  /* mensaje corrupto (magic/estructura) */
    TUXRTD_E_VERSION  = -2,  /* versión de protocolo incompatible */
    TUXRTD_E_INVALID  = -3,  /* parámetros inválidos */
    TUXRTD_E_NOTSUP   = -4,  /* operación no soportada en esta plataforma */
    TUXRTD_E_PERM     = -5,  /* faltan privilegios/capacidades */
    TUXRTD_E_BUSY     = -6,  /* recurso ocupado por una petición incompatible */
    TUXRTD_E_IO       = -7,  /* error de E/S */
    TUXRTD_E_NOTFOUND = -8,  /* no existe lease/sesión */
    TUXRTD_E_INTERNAL = -9,  /* fallo interno del daemon */
} tuxrtd_err_t;

/* -------------------------------------------------------------------------- */
/* Banderas del mensaje                                                        */
/* -------------------------------------------------------------------------- */
#define TUXRTD_FLAG_NONE   0x0000u
#define TUXRTD_FLAG_FORCE  0x0001u /* re-aplicar aunque el perfil ya esté activo */

/* v0.2 — Banderas de capacidad de un NÚCLEO (campo `flags` de COREINFO). */
#define TUXRTD_COREFLAG_NONE         0x0000u
#define TUXRTD_COREFLAG_HOUSEKEEPING 0x0001u /* nunca aislable: periféricos/IRQ (incluye el núcleo de CPU0) */
#define TUXRTD_COREFLAG_ISOLATABLE   0x0002u /* asignable a tiempo real (núcleo físico libre de housekeeping) */
#define TUXRTD_COREFLAG_SMT          0x0004u /* comparte núcleo físico con otros hilos lógicos (SMT) */

/* -------------------------------------------------------------------------- */
/* Broker de núcleos (v0.2): codificación de QUERY y COREINFO                  */
/* -------------------------------------------------------------------------- */
/* El POD conserva su tamaño fijo (680 B). Por ello el broker de núcleos NO
 * añade campos: la información se transporta en campos existentes con semántica
 * documentada y ámbito por comando (el significado depende de `cmd`).
 *
 * ACQUIRE (app -> daemon):
 *   - `text`  = nombre de aplicación del cliente (máx. TUXRTD_APP_NAME_LEN).
 *     Queda registrado como dueño del lease. Vacío => nombre genérico.
 *   - `cpus[]`/`n_cpus` = CPUs solicitadas; vacío => reserva automática.
 *     La reserva automática escoge desde el ÚLTIMO núcleo hacia core1 y NUNCA
 *     incluye el núcleo de CPU0 (housekeeping).
 *
 * QUERY (petición: sin campos) -> TUXRTD_RSP_CORES con los núcleos libres:
 *   - `n_cpus`   = nº de núcleos libres.
 *   - `cpus[]`   = índices de los núcleos libres, de MAYOR a menor (mismo orden
 *                  en que se reservarían).
 *   - `state`    = tuxrtd_state_t agregado del daemon (como STATUS).
 *   - `profile`  = perfil activo (NONE si OFF).
 *   - `seq`      = nº de leases activos (como STATUS).
 *   - `text`     = resumen legible.
 *
 * COREINFO (petición: `cpus[0]` = índice de CPU, `n_cpus` = 1) -> detalle de
 * ese núcleo en una respuesta TUXRTD_RSP_CORES:
 *   - `state`    = tuxrtd_core_state_t (FREE / USED / HOUSEKEEPING).
 *   - `flags`    = TUXRTD_COREFLAG_* (capacidades del núcleo).
 *   - `profile`  = tuxrtd_profile_t aplicado al núcleo (NONE si libre).
 *   - `pid`      = PID del proceso dueño (0 si libre).
 *   - `session`  = id de lease del dueño (0 si libre).
 *   - `text`     = nombre de la aplicación dueña (vacío si libre).
 *   - `cpus[0]`  = índice de CPU consultado (eco).
 *   - `cpus[1]`  = UID del dueño (0 si libre).
 *   - `cpus[2]`  = nº de hermanos SMT del núcleo (incluye la propia CPU).
 *   - `cpus[3..3+n-1]` = índices lógicos de los hermanos SMT.
 *   - `n_cpus`   = tamaño válido del vector `cpus[]` (= 3 + hermanos SMT).
 */

/* -------------------------------------------------------------------------- */
/* Mensaje (POD de tamaño fijo)                                                */
/* -------------------------------------------------------------------------- */
typedef struct {
    uint32_t magic;                      /* TUXRTD_PROTO_MAGIC */
    uint16_t version;                    /* TUXRTD_PROTO_VERSION */
    uint16_t cmd;                        /* tuxrtd_cmd_t */
    uint32_t seq;                        /* id de transacción (eco en la respuesta) */
    int32_t  status;                     /* tuxrtd_err_t (0 = OK) */
    uint32_t profile;                    /* tuxrtd_profile_t solicitado/activo */
    uint32_t session;                    /* id de lease asignado (respuestas) */
    uint32_t flags;                      /* TUXRTD_FLAG_* */
    int32_t  pid;                        /* informativo: PID del cliente */
    uint32_t state;                      /* tuxrtd_state_t (respuestas) */
    uint32_t n_cpus;                     /* nº de elementos válidos en cpus[] */
    uint32_t cpus[TUXRTD_MAX_CPUS];      /* CPUs solicitadas (vacío = auto) */
    char     text[TUXRTD_TEXT_LEN];      /* diagnóstico legible (NUL-terminado) */
} tuxrtd_msg_t;

/* -------------------------------------------------------------------------- */
/* Helpers inline (sin estado, sin asignación)                                 */
/* -------------------------------------------------------------------------- */

/* Inicializa un mensaje con los valores por defecto del protocolo. */
static inline void tuxrtd_msg_init(tuxrtd_msg_t* m, uint16_t cmd) {
    if (m == NULL) {
        return;
    }
    m->magic   = TUXRTD_PROTO_MAGIC;
    m->version = (uint16_t)TUXRTD_PROTO_VERSION;
    m->cmd     = cmd;
    m->seq     = 0u;
    m->status  = (int32_t)TUXRTD_OK;
    m->profile = (uint32_t)TUXRTD_PROFILE_NONE;
    m->session = 0u;
    m->flags   = TUXRTD_FLAG_NONE;
    m->pid     = 0;
    m->state   = (uint32_t)TUXRTD_STATE_OFF;
    m->n_cpus  = 0u;
    for (size_t i = 0; i < (size_t)TUXRTD_MAX_CPUS; i++) {
        m->cpus[i] = 0u;
    }
    for (size_t i = 0; i < (size_t)TUXRTD_TEXT_LEN; i++) {
        m->text[i] = '\0';
    }
}

/* Valida la cabecera de un mensaje recibido. Devuelve 1 si es válido. */
static inline int tuxrtd_msg_valid(const tuxrtd_msg_t* m) {
    if (m == NULL) {
        return 0;
    }
    if (m->magic != TUXRTD_PROTO_MAGIC) {
        return 0;
    }
    if (m->version != (uint16_t)TUXRTD_PROTO_VERSION) {
        return 0;
    }
    if (m->n_cpus > (uint32_t)TUXRTD_MAX_CPUS) {
        return 0;
    }
    return 1;
}

/* Escribe un texto de diagnóstico garantizando terminación NUL y sin
 * desbordar. No usa strncpy para dejar el búfer siempre terminado. */
static inline void tuxrtd_msg_set_text(tuxrtd_msg_t* m, const char* s) {
    if (m == NULL) {
        return;
    }
    size_t i = 0;
    if (s != NULL) {
        for (; i < (size_t)TUXRTD_TEXT_LEN - 1u && s[i] != '\0'; i++) {
            m->text[i] = s[i];
        }
    }
    m->text[i] = '\0';
}

#ifdef __cplusplus
}
#endif

#endif /* TUXRTD_TUXRTD_PROTO_H */
