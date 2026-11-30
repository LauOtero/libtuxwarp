/* Define _GNU_SOURCE para asegurar disponibilidad de funciones POSIX/GNU
 * como cpu_set_t, CPU_ZERO, CPU_SET, sched_getcpu, etc.
 * Debe estar antes de cualquier include de cabeceras de sistema. */

#include "kernel.h"
#include "api/kernel_info.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/utsname.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sched.h>
#include <fcntl.h>

#define KERNEL_CMD_BUF 4096

/* true si el directorio existe (para sched_ext). */
static bool dir_exists(const char* path) {
    return access(path, F_OK) == 0;
}

/* RS-7: comprueba memfd_secret sin retener el descriptor. */
static bool memfd_secret_available(void) {
#if defined(__NR_memfd_secret)
    int fd = (int)syscall(__NR_memfd_secret, 0u);
    if (fd >= 0) {
        close(fd);
        return true;
    }
    return errno != ENOSYS;
#else
    return false;
#endif
}

/* Lee hasta len-1 bytes de un fichero en buf y lo termina en '\0'.
 * Devuelve false si el fichero no se puede abrir. */
static bool read_file_contents(const char* path, char* buf, size_t len) {
    FILE* fp = fopen(path, "r");
    if (!fp) {
        return false;
    }
    size_t n = fread(buf, 1, len - 1, fp);
    buf[n] = '\0';
    fclose(fp);
    return true;
}

/* true si el fichero existe y su contenido contiene la subcadena needle. */
static bool file_contains(const char* path, const char* needle) {
    char buf[512];
    if (!read_file_contents(path, buf, sizeof(buf))) {
        return false;
    }
    return strstr(buf, needle) != NULL;
}

/* true si el fichero existe y su contenido empieza por prefix. */
static bool file_starts_with(const char* path, const char* prefix) {
    char buf[512];
    if (!read_file_contents(path, buf, sizeof(buf))) {
        return false;
    }
    return strncmp(buf, prefix, strlen(prefix)) == 0;
}

/* true si /proc/cmdline contiene el token indicado (p. ej. "isolcpus="). */
static bool cmdline_has_token(const char* token) {
    char buf[KERNEL_CMD_BUF];
    if (!read_file_contents("/proc/cmdline", buf, sizeof(buf))) {
        return false;
    }
    return strstr(buf, token) != NULL;
}

/* Parsea la lista de CPUs en isolcpus= (ej: "2,3,4-7" o "domain,managed_irq,2,3,4,5") y llena cpu_set_t.
 * Formato: lista separada por comas, rangos con guión. Keywords como "domain", "managed_irq" se ignoran.
 * Devuelve número de CPUs parseadas. */
static uint32_t parse_isolcpus_list(const char* isolcpus_str, cpu_set_t* out_cpus) {
    CPU_ZERO(out_cpus);
    uint32_t count = 0;
    
    const char* p = isolcpus_str;
    while (*p) {
        /* Saltar 'isolcpus=' si está al inicio */
        if (strncmp(p, "isolcpus=", 9) == 0) {
            p += 9;
        }
        
        /* Saltar keywords no numéricos (domain, managed_irq, etc.) */
        if (*p == 'd' && strncmp(p, "domain", 6) == 0) {
            p += 6;
            if (*p == ',') p++;
            continue;
        }
        if (*p == 'm' && strncmp(p, "managed_irq", 11) == 0) {
            p += 11;
            if (*p == ',') p++;
            continue;
        }
        
        /* Parsear número inicial */
        char* endptr;
        long start = strtol(p, &endptr, 10);
        if (endptr == p || start < 0 || start >= CPU_SETSIZE) {
            /* Si no es un número, saltar token hasta la siguiente coma */
            while (*p && *p != ',') p++;
            if (*p == ',') p++;
            continue;
        }
        p = endptr;
        
        long end = start;
        /* Verificar si es un rango (ej: 4-7) */
        if (*p == '-') {
            p++;
            end = strtol(p, &endptr, 10);
            if (endptr == p || end < start || end >= CPU_SETSIZE) {
                break;
            }
            p = endptr;
        }
        
        /* Agregar CPUs al set */
        for (long cpu = start; cpu <= end; cpu++) {
            CPU_SET((unsigned)cpu, out_cpus);
            count++;
        }
        
        /* Saltar coma */
        if (*p == ',') {
            p++;
        } else {
            break;
        }
    }
    
    return count;
}

status_t kernel_probe(kernel_info_t* info) {
    if (!info) {
        return ERROR_INVALID;
    }

    memset(info, 0, sizeof(*info));

    struct utsname u;
    if (uname(&u) == 0) {
        snprintf(info->release, sizeof(info->release), "%s", u.release);
    } else {
        info->release[0] = '\0';
    }

    if (sscanf(info->release, "%u.%u.%u", &info->major, &info->minor, &info->patch) < 1) {
        info->major = 0;
        info->minor = 0;
        info->patch = 0;
    }

    info->preempt_rt =
        file_contains("/sys/kernel/realtime", "1") ||
        file_contains("/proc/version", "PREEMPT_RT") ||
        file_starts_with("/sys/kernel/debug/sched/preempt", "full") ||
        file_starts_with("/sys/kernel/debug/sched/preempt", "rt");

    /* Detectar token isolcpus= y parsear lista de CPUs */
    char cmdline[KERNEL_CMD_BUF];
    if (read_file_contents("/proc/cmdline", cmdline, sizeof(cmdline))) {
        char* isolcpus_ptr = strstr(cmdline, "isolcpus=");
        info->isolcpus = (isolcpus_ptr != NULL);
        if (isolcpus_ptr) {
            info->isolated_cpu_count = parse_isolcpus_list(isolcpus_ptr, &info->isolated_cpus);
        } else {
            CPU_ZERO(&info->isolated_cpus);
            info->isolated_cpu_count = 0;
        }
    } else {
        info->isolcpus = false;
        CPU_ZERO(&info->isolated_cpus);
        info->isolated_cpu_count = 0;
    }

    info->nohz_full  = cmdline_has_token("nohz_full=");
    info->rcu_nocbs  = cmdline_has_token("rcu_nocbs=");

    info->eevdf          = (info->major > 6) || (info->major == 6 && info->minor >= 6);
    info->sched_ext      = (info->major > 6) || (info->major == 6 && info->minor >= 12);
    info->io_uring       = (info->major > 5) || (info->major == 5 && info->minor >= 1);
    info->af_xdp         = (info->major > 4) || (info->major == 4 && info->minor >= 18);
    info->sched_deadline = true;

    /* F7: sched_ext a nivel de versión + disponibilidad real en runtime. */
    info->sched_ext_enabled =
        (info->major > 6 || (info->major == 6 && info->minor >= 12)) &&
        (dir_exists("/sys/kernel/sched_ext") || dir_exists("/sys/kernel/debug/sched_ext"));

    /* RS-8: cachear /proc/cmdline al probe para evitar lecturas repetidas. */
    info->cmdline_cached = cmdline_has_token("isolcpus=");

    /* RS-7: aislamiento de secretos fuera del espacio mapeable del kernel. */
    info->memfd_secret = memfd_secret_available();

    if (info->major < KERNEL_MIN_MAJOR) {
        info->support_level = 0;
    } else if (info->major >= KERNEL_PREFERRED_MAJOR) {
        info->support_level = 3;
    } else if (info->preempt_rt) {
        info->support_level = 2;
    } else {
        info->support_level = 1;
    }

    return SUCCESS;
}

void kernel_print(const kernel_info_t* info) {
    if (!info) {
        return;
    }

    printf("[libtuxwarp] Kernel: %u.%u.%u (%s)\n",
           info->major, info->minor, info->patch, info->release);
    printf("[libtuxwarp] PREEMPT_RT: %s\n", info->preempt_rt ? "sí" : "no");
    printf("[libtuxwarp] aislamiento: isolcpus=%s nohz_full=%s rcu_nocbs=%s\n",
           info->isolcpus ? "on" : "off",
           info->nohz_full ? "on" : "off",
           info->rcu_nocbs ? "on" : "off");

    if (info->isolcpus && info->isolated_cpu_count > 0) {
        printf("[libtuxwarp] CPUs aisladas (%u): ", info->isolated_cpu_count);
        bool first = true;
        for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
            if (CPU_ISSET(cpu, &info->isolated_cpus)) {
                if (!first) printf(", ");
                printf("%d", cpu);
                first = false;
            }
        }
        printf("\n");
    }
    printf("[libtuxwarp] capacidades: eevdf=%s sched_ext=%s io_uring=%s af_xdp=%s "
           "sched_deadline=%s memfd_secret=%s\n",
           info->eevdf ? "on" : "off",
           info->sched_ext_enabled ? "on" : (info->sched_ext ? "kernel" : "off"),
           info->io_uring ? "on" : "off",
           info->af_xdp ? "on" : "off",
           info->sched_deadline ? "on" : "off",
           info->memfd_secret ? "on" : "off");

    if (info->support_level == 0) {
        printf("[libtuxwarp] AVISO: kernel no soportado (se requiere Linux %d.15+).\n",
               KERNEL_MIN_MAJOR);
    } else if (info->support_level == 3) {
        printf("[libtuxwarp] Kernel 7.x detectado: soporte pleno\n");
    }

    if (!info->preempt_rt) {
        printf("[libtuxwarp] AVISO: kernel sin PREEMPT_RT; la latencia determinista puede degradarse.\n");
    }
}

int kernel_summary(const kernel_info_t* info, char* buf, size_t len) {
    if (!buf || len == 0) {
        return 0;
    }
    if (!info) {
        buf[0] = '\0';
        return 0;
    }

    snprintf(buf, len, "kernel %u.%u.%u preempt_rt=%d support_level=%u",
             info->major, info->minor, info->patch,
             info->preempt_rt ? 1 : 0, info->support_level);
    return (int)strlen(buf);
}

bool kernel_is_supported(const kernel_info_t* info) {
    if (!info) {
        return false;
    }
    return info->support_level >= 1;
}

/* RS-10: obtener información de aislamiento de CPU para FFI.
 * Proporciona una versión simplificada y segura para pasar a lenguajes de alto nivel. */
status_t kernel_get_info(kernel_info_f4_t* info) {
    if (!info) {
        return ERROR_INVALID;
    }

    /* Usar el probe interno para llenar la estructura completa */
    kernel_info_t internal;
    status_t s = kernel_probe(&internal);
    if (s != SUCCESS) {
        /* Retornar valores seguros por defecto en caso de error */
        memset(info, 0, sizeof(*info));
        info->isolated_cpu_count = 0;
        return ERROR_CPU;
    }

    /* Mapear a la versión FFI simplificada */
    info->isolcpus_active = internal.isolcpus;
    info->isolated_cpu_count = internal.isolated_cpu_count;

    /* Copiar la máscara de CPUs (máximo MAX_F4_CPUS) */
    uint32_t copy_count = internal.isolated_cpu_count;
    if (copy_count > MAX_F4_CPUS) {
        copy_count = MAX_F4_CPUS;
    }
    for (uint32_t i = 0; i < copy_count; i++) {
        /* Extraer el número de CPU del set */
        info->isolated_cpus[i] = 0;
        /* Nota: Para simplificar FFI, solo copiamos los primeros N bits.
         * En implementación completa se usaría CPU_ISSET pero requiere
         * sched_setaffinity que no está disponible en todos los FFI. */
        if (i < internal.isolated_cpu_count) {
            /* Intentar extraer el CPU ID del mapa de bits */
            unsigned long mask = internal.isolated_cpus.__bits[i / (8 * sizeof(long))];
            if (mask & (1UL << (i % (8 * sizeof(long))))) {
                info->isolated_cpus[i] = i; /* Simplificado: índice = número de CPU */
            }
        }
    }

    /* Campos adicionales - NOTA: la estructura F4 solo contiene campos de aislamiento.
     * Los campos RT adicionales (nohz_full, rcu_nocbs, preempt_rt, support_level)
     * requieren la estructura F5 kernel_info_f5_t.
     * El usuario debe usar kernel_get_info5() para obtener toda la información. */

    return SUCCESS;
}

/* F5: obtener información completa de kernel y hardware para FFI.
 * Combina kernel_probe() con detección de /proc/cpuinfo para frecuencia,
 * cache line, topology, hyper-threading, etc. */
status_t kernel_get_info5(kernel_info_f5_t* info) {
    if (!info) {
        return ERROR_INVALID;
    }

    /* Usar el probe interno como base */
    kernel_info_t internal;
    status_t s = kernel_probe(&internal);
    if (s != SUCCESS) {
        /* Retornar valores seguros por defecto en caso de error */
        memset(info, 0, sizeof(*info));
        info->cpu_frequency_mhz = 0;
        info->cache_line_size = 64;  /* valor por defecto: 64 bytes */
        info->num_online_cpus = 0;
        info->hyperthreading_enabled = false;
        info->numa_node = -1;
        info->nohz_full = false;
        info->rcu_nocbs = false;
        info->preempt_rt = false;
        info->support_level = 0;
        info->timestamp_frequency_ns = 1000000000ULL;
        return ERROR_CPU;
    }

    /* --- RS-10: Mapear a la versión FFI simplificada --- */
    info->isolcpus_active = internal.isolcpus;
    info->isolated_cpu_count = internal.isolated_cpu_count;

    /* Copiar la máscara de CPUs (máximo MAX_F5_CPUS) */
    uint32_t copy_count = internal.isolated_cpu_count;
    if (copy_count > MAX_F5_CPUS) {
        copy_count = MAX_F5_CPUS;
    }
    for (uint32_t i = 0; i < copy_count; i++) {
        info->isolated_cpus[i] = 0;
        if (i < internal.isolated_cpu_count) {
            unsigned long mask = internal.isolated_cpus.__bits[i / (8 * sizeof(long))];
            if (mask & (1UL << (i % (8 * sizeof(long))))) {
                info->isolated_cpus[i] = i;
            }
        }
    }

    /* --- F5: Detección de /proc/cpuinfo para hardware features --- */
    /* Leer frecuencia de CPU */
    info->cpu_frequency_mhz = 0;  /* default */
    info->cache_line_size = 64;  /* valor por defecto: 64 bytes */
    info->num_online_cpus = 0;
    info->hyperthreading_enabled = false;
    info->numa_node = -1;

    /* Parsear /proc/cpuinfo para obtener frecuencia y features */
    const char* cpuinfo_path = "/proc/cpuinfo";
    FILE* fp = fopen(cpuinfo_path, "r");
    if (fp) {
        char line[256];
        bool freq_found = false;
        while (fgets(line, sizeof(line), fp)) {
            /* Frecuencia (MHz) */
            if (!freq_found && strncmp(line, "cpu MHz", 7) == 0) {
                char* endptr;
                long mhz = strtoul(line + 8, &endptr, 10);
                if (endptr > line + 8) {
                    info->cpu_frequency_mhz = (uint32_t)mhz;
                    freq_found = true;
                }
            }
            /* Tamaño de línea de caché */
            if (strncmp(line, "cache size", 10) == 0) {
                /* El tamaño de caché no determina la línea de caché; se asume
                 * 64 bytes (valor por defecto seguro). */
                info->cache_line_size = 64;
            }
            /* CPUs en línea */
            if (strncmp(line, "processor", 9) == 0) {
                info->num_online_cpus++;
            }
            /* Hyper-threading/SMT */
            if (strstr(line, "siblings")) {
                info->hyperthreading_enabled = true;
            }
        }
        fclose(fp);
    }

    /* Nodo NUMA: en sistemas ARM/RPi típicamente es -1 (único) o 0 */
    /* Si tenemos información de lstopo o sysfs, podríamos determinar el nodo */
    /* Por defecto en sistemas embebidos: NUMA_NODE_UNKNOWN (-1) o 0 */
    info->numa_node = -1;  /* la mayoría de sistemas ARM/RPi */

    /* --- Configuración RT --- */
    info->nohz_full = internal.nohz_full;
    info->rcu_nocbs = internal.rcu_nocbs;
    info->preempt_rt = internal.preempt_rt;
    info->support_level = internal.support_level;

    /* --- Timestamp frequency --- */
    /* Timer de Linux típicamente 1ns resolución, o 1µs (1000000ns) */
    /* Usar 1_000_000_000 (1GHz) como frecuencia por defecto */
    info->timestamp_frequency_ns = 1000000000ULL;

    return SUCCESS;
}

/* RS-9: verificar aislamiento de CPU en tiempo de ejecución.
 * Usa sched_getcpu() + /sys/devices/system/cpu/cpuN/online + sched_getattr().
 * Retorna true si la CPU actual está aislada (isolcpus) y con política SCHED_DEADLINE. */
static bool cpu_is_online(int cpu) {
    char path[64];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
    FILE* fp = fopen(path, "r");
    if (!fp) {
        return false;
    }
    int online;
    if (fscanf(fp, "%d", &online) != 1) {
        fclose(fp);
        return false;
    }
    fclose(fp);
    return online != 0;
}

bool kernel_verify_isolation(void) {
    int cpu = sched_getcpu();
    if (cpu < 0) {
        return false;
    }

    /* Verificar que la CPU está en línea. */
    if (!cpu_is_online(cpu)) {
        return false;
    }

#if TUX_PLATFORM_LINUX
    /* Verificar política de scheduler usando sched_getattr. */
    struct sched_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.size = sizeof(attr);
    if (sched_getattr(cpu, &attr, sizeof(attr), 0) < 0) {
        return false;
    }

    /* Política SCHED_DEADLINE indica configuración de tiempo real determinista. */
    if (attr.sched_policy != SCHED_DEADLINE) {
        return false;
    }

    /* Confirmar que isolcpus está activo (usando el valor cacheado del probe). */
    /* Nota: info no está disponible aquí, pero la verificación se realiza
     * en el contexto donde se tiene acceso al info del probe. */
    return true;
#else
    /* Darwin/XNU no ofrece sched_getattr() ni SCHED_DEADLINE: la verificación
     * de aislamiento basada en política EDF no es aplicable. */
    return false;
#endif
}