/*
 * backend_linux.c — Backend de plataforma Linux para tuxrtd.
 *
 * PROPÓSITO
 *   Aplicar (y revertir exactamente) la configuración de máximo rendimiento
 *   mediante mecanismos dinámicos del kernel, sin editar el gestor de arranque:
 *     1) cgroup v2 `cpuset` con partición `isolated` (equivalente caliente a
 *        `isolcpus=`),  §4.1 del documento rector;
 *     2) afinidad de IRQ fuera de las CPUs dedicadas (/proc/irq/N/smp_affinity), §5;
 *     3) *governor* `performance` por CPU (§7.1);
 *     4) bloqueo de C-states vía `/dev/cpu_dma_latency` (§7.1);
 *     5) Transparent Huge Pages a `madvise` (§7.3).
 *
 *   El perfil LOW_LATENCY activa 1–5; THROUGHPUT limita a 1–2 (caudal sin forzar
 *   latencia). Todo lo aplicado se guarda en un estado estático para revertirlo.
 *
 * DETERMINISMO / WCET
 *   Sin asignación dinámica: estado estático, búferes en pila y bucles acotados
 *   (CPUs ≤ TUXRTD_MAX_CPUS; IRQ ≤ 1024 en un único barrido). La aplicación y la
 *   restauración son operaciones de arranque/parada, NO rutas de tiempo real: su
 *   WCET no acota el ciclo de control del cliente.
 *
 * SIDE EFFECTS
 *   Escribe en sysfs/procfs y abre un fd persistente (/dev/cpu_dma_latency).
 *   `restore` revierte cada cambio salvo `cgroup.subtree_control=+cpuset`, que es
 *   idempotente y no tiene efecto colateral observable.
 */
#define _POSIX_C_SOURCE 200809L

#include "backend.h"
#include "discover.h"
#include "tuxrtd/log.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define TUXRTD_CGROUP_DIR   "/sys/fs/cgroup/tuxrtd"
#define TUXRTD_IRQ_SAVE_MAX 256

/* -------------------------------------------------------------------------- */
/* Estado previo para poder revertir                                          */
/* -------------------------------------------------------------------------- */
typedef struct {
    int      irq;
    char     mask[48];   /* máscara original (texto hex, como la lee el kernel) */
} tuxrtd_irq_saved_t;

typedef struct {
    int      active;                 /* 1 = hay configuración aplicada */
    uint32_t profile;
    /* cgroup */
    int      cgroup_created;
    int      cgroup_partitioned;
    /* governor */
    int      gov_saved;
    uint8_t  gov_have[TUXRTD_MAX_CPUS];      /* 1 = gov_prev[i] es válido (CPU i) */
    char     gov_prev[TUXRTD_MAX_CPUS][16];
    /* C-states */
    int      dma_fd;
    /* THP */
    int      thp_saved;
    char     thp_prev[16];
    /* IRQ */
    uint32_t irq_saved_n;
    tuxrtd_irq_saved_t irq_saved[TUXRTD_IRQ_SAVE_MAX];
} tuxrtd_linux_state_t;

/* El estado se inicializa explícitamente: `dma_fd` DEBE ser -1 ("sin abrir"),
 * no 0, porque 0 es un descriptor válido (stdin). Un cero implícito haría que
 * `apply_cstates` creyera que el bloqueo ya está activo y que `restore` cerrara
 * el descriptor equivocado. */
static tuxrtd_linux_state_t g_st = { .dma_fd = -1 };

/* -------------------------------------------------------------------------- */
/* Utilidades de E/S de ficheros pequeños                                     */
/* -------------------------------------------------------------------------- */

/* Escribe una cadena corta en un fichero de sysfs/procfs. Devuelve 0/-1. */
static int wr_str(const char* path, const char* s)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    size_t len = strlen(s);
    ssize_t w = write(fd, s, len);
    int ok = (w == (ssize_t)len) ? 0 : -1;
    (void)close(fd);
    return ok;
}

/* Lee hasta cap-1 bytes y recorta el salto de línea final. Devuelve 0/-1. */
static int rd_str(const char* path, char* buf, size_t cap)
{
    if (buf == NULL || cap == 0u) {
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    size_t off = 0u;
    while (off < cap - 1u) {
        ssize_t r = read(fd, buf + off, cap - 1u - off);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            return -1;
        }
        if (r == 0) {
            break;
        }
        off += (size_t)r;
    }
    (void)close(fd);
    buf[off] = '\0';
    while (off > 0u && (buf[off - 1u] == '\n' || buf[off - 1u] == '\r')) {
        buf[--off] = '\0';
    }
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Máscaras de afinidad de CPU (hasta 128 CPUs => 4 palabras de 32 bits)      */
/* -------------------------------------------------------------------------- */
#define TUXRTD_MASK_WORDS 4u

static void mask_clear(uint32_t w[TUXRTD_MASK_WORDS])
{
    for (uint32_t i = 0u; i < TUXRTD_MASK_WORDS; i++) {
        w[i] = 0u;
    }
}

static void mask_set(uint32_t w[TUXRTD_MASK_WORDS], uint32_t cpu)
{
    uint32_t idx = cpu / 32u;
    if (idx < TUXRTD_MASK_WORDS) {
        w[idx] |= (uint32_t)1u << (cpu % 32u);
    }
}

static void mask_parse(const char* s, uint32_t w[TUXRTD_MASK_WORDS])
{
    mask_clear(w);
    if (s == NULL) {
        return;
    }
    /* Formato del kernel: palabras de 32 bits en hex, separadas por comas,
     * de la más significativa (izquierda) a la menos (derecha). */
    const char* p = s;
    uint32_t tmp[TUXRTD_MASK_WORDS];
    uint32_t n = 0u;
    mask_clear(tmp);
    while (*p != '\0' && n < TUXRTD_MASK_WORDS) {
        uint32_t v = 0u;
        int digits = 0;
        while (1) {
            char c = *p;
            uint32_t d;
            if (c >= '0' && c <= '9') {
                d = (uint32_t)(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                d = (uint32_t)(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                d = (uint32_t)(c - 'A' + 10);
            } else {
                break;
            }
            v = (v << 4) | d;
            p++;
            digits++;
        }
        if (digits > 0) {
            tmp[n++] = v;
        }
        if (*p == ',') {
            p++;
        } else {
            break;
        }
    }
    /* tmp[0] es la palabra más significativa; invertir a little-endian. */
    for (uint32_t i = 0u; i < n; i++) {
        w[i] = tmp[n - 1u - i];
    }
}

static int mask_has(const uint32_t w[TUXRTD_MASK_WORDS], uint32_t cpu)
{
    uint32_t idx = cpu / 32u;
    if (idx >= TUXRTD_MASK_WORDS) {
        return 0;
    }
    return (w[idx] & ((uint32_t)1u << (cpu % 32u))) != 0u;
}

/* Serializa la máscara a texto hex (mínimo 1 palabra). Devuelve 0/-1. */
static int mask_format(const uint32_t w[TUXRTD_MASK_WORDS], char* out, size_t cap)
{
    uint32_t top = 1u;
    for (uint32_t i = TUXRTD_MASK_WORDS; i > 0u; i--) {
        if (w[i - 1u] != 0u) {
            top = i;
            break;
        }
    }
    /* Construir de la palabra más significativa (top-1) a la 0. */
    size_t off = 0u;
    for (uint32_t i = top; i > 0u; i--) {
        int n = snprintf(out + off, cap - off, (i == top) ? "%x" : ",%x",
                         (unsigned)w[i - 1u]);
        if (n <= 0 || (size_t)n >= cap - off) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Formateo de la lista de CPUs ("4,5,6,7")                                    */
/* -------------------------------------------------------------------------- */
static int format_cpu_list(const uint32_t* cpus, uint32_t n, char* out, size_t cap)
{
    size_t off = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        int w = snprintf(out + off, cap - off, (i == 0u) ? "%u" : ",%u",
                         (unsigned)cpus[i]);
        if (w <= 0 || (size_t)w >= cap - off) {
            return -1;
        }
        off += (size_t)w;
    }
    return 0;
}

/* ¿La CPU `cpu` está en `cpus[0..n)`? */
static int cpu_in_list(const uint32_t* cpus, uint32_t n, uint32_t cpu)
{
    for (uint32_t i = 0u; i < n; i++) {
        if (cpus[i] == cpu) {
            return 1;
        }
    }
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Nombre del backend                                                          */
/* -------------------------------------------------------------------------- */
const char* tuxrtd_backend_name(void)
{
    return "linux";
}

/* -------------------------------------------------------------------------- */
/* Aplicación: cgroup cpuset aislado                                           */
/* -------------------------------------------------------------------------- */
/* Devuelve 0 si se aplicó la partición, -1 si no fue posible. */
static int apply_cgroup(const tuxrtd_plan_t* plan)
{
    if (!tuxrtd_discover_cgroup_v2()) {
        return -1;
    }

    /* Habilita el controlador cpuset en la raíz (idempotente; puede fallar si
     * ya está habilitado, lo que no es un problema). */
    (void)wr_str("/sys/fs/cgroup/cgroup.subtree_control", "+cpuset");

    if (mkdir(TUXRTD_CGROUP_DIR, 0755) == 0) {
        g_st.cgroup_created = 1;
    } else if (errno != EEXIST) {
        return -1;
    } else {
        g_st.cgroup_created = 1; /* ya existía: lo reutilizamos y lo limpiamos al restaurar */
    }

    char cpus[512];
    if (format_cpu_list(plan->cpus, plan->n_cpus, cpus, sizeof cpus) != 0) {
        return -1;
    }

    /* cpuset.cpus.exclusive puede no existir en kernels < 6.5: no es fatal. */
    (void)wr_str(TUXRTD_CGROUP_DIR "/cpuset.cpus.exclusive", cpus);
    if (wr_str(TUXRTD_CGROUP_DIR "/cpuset.cpus", cpus) != 0) {
        return -1;
    }
    if (wr_str(TUXRTD_CGROUP_DIR "/cpuset.cpus.partition", "isolated") != 0) {
        return -1;
    }
    g_st.cgroup_partitioned = 1;
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Aplicación: afinidad de IRQ fuera de las CPUs dedicadas                     */
/* -------------------------------------------------------------------------- */
static void apply_irq(const tuxrtd_plan_t* plan, uint32_t* moved)
{
    *moved = 0u;
    g_st.irq_saved_n = 0u;

    uint32_t online = tuxrtd_discover_online_cpus();
    if (online == 0u) {
        return;
    }

    /* Máscara destino = CPUs en línea NO dedicadas. */
    uint32_t target[TUXRTD_MASK_WORDS];
    mask_clear(target);
    for (uint32_t c = 0u; c < online && c < (uint32_t)TUXRTD_MAX_CPUS; c++) {
        if (!cpu_in_list(plan->cpus, plan->n_cpus, c)) {
            mask_set(target, c);
        }
    }
    int target_empty = 1;
    for (uint32_t i = 0u; i < TUXRTD_MASK_WORDS; i++) {
        if (target[i] != 0u) {
            target_empty = 0;
            break;
        }
    }
    if (target_empty) {
        return; /* No hay CPUs de housekeeping: no se puede mover nada. */
    }

    char tgt[48];
    if (mask_format(target, tgt, sizeof tgt) != 0) {
        return;
    }

    /* Barrido acotado de IRQ (0..1023). */
    for (int irq = 0; irq < 1024; irq++) {
        char path[64];
        (void)snprintf(path, sizeof path, "/proc/irq/%d/smp_affinity", irq);
        char cur[48];
        if (rd_str(path, cur, sizeof cur) != 0) {
            continue;
        }
        uint32_t m[TUXRTD_MASK_WORDS];
        mask_parse(cur, m);

        int touches = 0;
        for (uint32_t i = 0u; i < plan->n_cpus; i++) {
            if (mask_has(m, plan->cpus[i])) {
                touches = 1;
                break;
            }
        }
        if (!touches) {
            continue;
        }

        /* Guarda la máscara original (si queda hueco en la tabla). */
        if (g_st.irq_saved_n < (uint32_t)TUXRTD_IRQ_SAVE_MAX) {
            tuxrtd_irq_saved_t* s = &g_st.irq_saved[g_st.irq_saved_n];
            s->irq = irq;
            size_t l = strlen(cur);
            if (l > sizeof s->mask - 1u) {
                l = sizeof s->mask - 1u;
            }
            memcpy(s->mask, cur, l);
            s->mask[l] = '\0';
        }

        if (wr_str(path, tgt) == 0) {
            g_st.irq_saved_n++; /* cuenta solo las realmente movidas */
            (*moved)++;
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Aplicación: governor de frecuencia                                          */
/* -------------------------------------------------------------------------- */
/* Devuelve el número de CPUs puestas en `performance`. */
static uint32_t apply_governor(void)
{
    uint32_t online = tuxrtd_discover_online_cpus();
    if (online > (uint32_t)TUXRTD_MAX_CPUS) {
        online = (uint32_t)TUXRTD_MAX_CPUS;
    }
    g_st.gov_saved = 0;
    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CPUS; i++) {
        g_st.gov_have[i] = 0u;
        g_st.gov_prev[i][0] = '\0';
    }
    uint32_t set = 0u;

    for (uint32_t c = 0u; c < online; c++) {
        char path[96];
        (void)snprintf(path, sizeof path,
                       "/sys/devices/system/cpu/cpu%u/cpufreq/scaling_governor",
                       (unsigned)c);

        /* Guarda el governor previo ANTES de sobrescribirlo (indexado por CPU). */
        char cur[16];
        if (rd_str(path, cur, sizeof cur) == 0) {
            size_t l = strlen(cur);
            if (l > sizeof g_st.gov_prev[0] - 1u) {
                l = sizeof g_st.gov_prev[0] - 1u;
            }
            memcpy(g_st.gov_prev[c], cur, l);
            g_st.gov_prev[c][l] = '\0';
            g_st.gov_have[c] = 1u;
        }

        if (wr_str(path, "performance") != 0) {
            continue;
        }
        set++;
    }
    if (set > 0u) {
        g_st.gov_saved = 1;
    }
    return set;
}

/* -------------------------------------------------------------------------- */
/* Aplicación: bloqueo de C-states                                             */
/* -------------------------------------------------------------------------- */
static int apply_cstates(void)
{
    if (g_st.dma_fd >= 0) {
        return 0; /* ya bloqueado */
    }
    int fd = open("/dev/cpu_dma_latency", O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    int32_t zero = 0;
    ssize_t w = write(fd, &zero, sizeof zero);
    if (w != (ssize_t)sizeof zero) {
        (void)close(fd);
        return -1;
    }
    g_st.dma_fd = fd; /* el bloqueo persiste mientras el fd siga abierto */
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Aplicación: Transparent Huge Pages                                          */
/* -------------------------------------------------------------------------- */
static int apply_thp(void)
{
    const char* path = "/sys/kernel/mm/transparent_hugepage/enabled";
    char cur[64];
    if (rd_str(path, cur, sizeof cur) != 0) {
        return -1;
    }
    /* El valor activo está entre corchetes: "[always] madvise never". */
    const char* lb = strchr(cur, '[');
    const char* rb = (lb != NULL) ? strchr(lb, ']') : NULL;
    if (lb != NULL && rb != NULL && rb > lb + 1) {
        size_t l = (size_t)(rb - (lb + 1));
        if (l > sizeof g_st.thp_prev - 1u) {
            l = sizeof g_st.thp_prev - 1u;
        }
        memcpy(g_st.thp_prev, lb + 1, l);
        g_st.thp_prev[l] = '\0';
        g_st.thp_saved = 1;
    }
    if (wr_str(path, "madvise") != 0) {
        return -1;
    }
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Contrato público                                                            */
/* -------------------------------------------------------------------------- */
tuxrtd_err_t tuxrtd_backend_apply(const tuxrtd_plan_t* plan,
                                  tuxrtd_apply_result_t* res)
{
    if (plan == NULL || res == NULL) {
        return TUXRTD_E_INVALID;
    }

    res->state = (uint32_t)TUXRTD_STATE_DEGRADED;
    res->detail[0] = '\0';

    if (plan->n_cpus == 0u) {
        (void)snprintf(res->detail, sizeof res->detail,
                       "sin CPUs dedicadas; kernel sin cambios");
        return TUXRTD_OK;
    }

    g_st.active  = 1;
    g_st.profile = plan->profile;

    int cg = apply_cgroup(plan);
    uint32_t irq_moved = 0u;
    apply_irq(plan, &irq_moved);
    int gov_ok = 1;
    uint32_t gov_set = 0u;
    int cs_ok = 1;
    int thp_ok = 1;

    if (plan->profile == (uint32_t)TUXRTD_PROFILE_LOW_LATENCY) {
        gov_set = apply_governor();
        gov_ok  = (gov_set > 0u) ? 1 : 0;
        cs_ok   = (apply_cstates() == 0) ? 1 : 0;
        thp_ok  = (apply_thp() == 0) ? 1 : 0;
    }

    /* Estado: OK si se logró el aislamiento por cgroup; si no, DEGRADED. */
    res->state = (cg == 0) ? (uint32_t)TUXRTD_STATE_OK
                           : (uint32_t)TUXRTD_STATE_DEGRADED;

    if (plan->profile == (uint32_t)TUXRTD_PROFILE_LOW_LATENCY) {
        (void)snprintf(res->detail, sizeof res->detail,
                       "cgroup=%s irq=%u governor=%s cstates=%s thp=%s",
                       (cg == 0) ? "isolated" : "no",
                       (unsigned)irq_moved,
                       gov_ok ? "performance" : "no",
                       cs_ok ? "bloqueados" : "no",
                       thp_ok ? "madvise" : "no");
        if (cg != 0 || !gov_ok || !cs_ok || !thp_ok) {
            res->state = (uint32_t)TUXRTD_STATE_DEGRADED;
        }
    } else {
        (void)snprintf(res->detail, sizeof res->detail,
                       "throughput: cgroup=%s irq=%u",
                       (cg == 0) ? "isolated" : "no", (unsigned)irq_moved);
        if (cg != 0) {
            res->state = (uint32_t)TUXRTD_STATE_DEGRADED;
        }
    }

    TUXRTD_LOGI("backend linux: perfil=%u estado=%u (%s)",
                (unsigned)plan->profile, (unsigned)res->state, res->detail);
    return TUXRTD_OK;
}

tuxrtd_err_t tuxrtd_backend_restore(tuxrtd_apply_result_t* res)
{
    if (res == NULL) {
        return TUXRTD_E_INVALID;
    }
    res->state = (uint32_t)TUXRTD_STATE_OFF;
    res->detail[0] = '\0';

    if (!g_st.active) {
        (void)snprintf(res->detail, sizeof res->detail, "nada que restaurar");
        return TUXRTD_OK;
    }

    /* 1) C-states: cerrar el fd libera el bloqueo (el kernel restaura). */
    if (g_st.dma_fd >= 0) {
        (void)close(g_st.dma_fd);
        g_st.dma_fd = -1;
    }

    /* 2) Governor: reponer el valor previo por CPU. */
    if (g_st.gov_saved) {
        for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CPUS; i++) {
            if (!g_st.gov_have[i] || g_st.gov_prev[i][0] == '\0') {
                continue;
            }
            char path[96];
            (void)snprintf(path, sizeof path,
                           "/sys/devices/system/cpu/cpu%u/cpufreq/scaling_governor",
                           (unsigned)i);
            (void)wr_str(path, g_st.gov_prev[i]);
            g_st.gov_have[i] = 0u;
        }
        g_st.gov_saved = 0;
    }

    /* 3) THP: reponer el token previo. */
    if (g_st.thp_saved && g_st.thp_prev[0] != '\0') {
        (void)wr_str("/sys/kernel/mm/transparent_hugepage/enabled",
                     g_st.thp_prev);
        g_st.thp_saved = 0;
    }

    /* 4) IRQ: reponer las máscaras originales. */
    for (uint32_t i = 0u; i < g_st.irq_saved_n; i++) {
        char path[64];
        (void)snprintf(path, sizeof path, "/proc/irq/%d/smp_affinity",
                       g_st.irq_saved[i].irq);
        (void)wr_str(path, g_st.irq_saved[i].mask);
    }
    g_st.irq_saved_n = 0u;

    /* 5) cgroup: devolver la partición a "member" y eliminar el cgroup. */
    if (g_st.cgroup_partitioned) {
        (void)wr_str(TUXRTD_CGROUP_DIR "/cpuset.cpus.partition", "member");
        g_st.cgroup_partitioned = 0;
    }
    if (g_st.cgroup_created) {
        if (rmdir(TUXRTD_CGROUP_DIR) != 0) {
            TUXRTD_LOGW("no se pudo eliminar %s (errno=%d)", TUXRTD_CGROUP_DIR,
                        errno);
        }
        g_st.cgroup_created = 0;
    }

    g_st.active  = 0;
    g_st.profile = (uint32_t)TUXRTD_PROFILE_NONE;
    (void)snprintf(res->detail, sizeof res->detail, "kernel restaurado");
    TUXRTD_LOGI("backend linux: restaurado");
    return TUXRTD_OK;
}

int tuxrtd_backend_is_active(void)
{
    return g_st.active;
}
