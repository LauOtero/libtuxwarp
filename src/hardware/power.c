#include "power.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include <dirent.h>
#include <sys/types.h>

/* ------------------------------------------------------------------------- */
/* Bloqueo de latencia DMA (/dev/cpu_dma_latency)                            */
/* ------------------------------------------------------------------------- */

status_t power_dma_latency_lock(power_dma_latency_handle_t* handle) {
    if (!handle) {
        return ERROR_INVALID;
    }

    handle->fd = -1;
    handle->previous_ns = 0;

    /* Abrir /dev/cpu_dma_latency. Requiere CAP_SYS_ADMIN o root. */
    int fd = open("/dev/cpu_dma_latency", O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == EACCES || errno == EPERM) {
            return ERROR_NOTSUP;
        }
        if (errno == ENOENT) {
            /* Dispositivo no existe (kernel sin CONFIG_CPU_IDLE o similar) */
            return ERROR_NOTSUP;
        }
        return ERROR_IO;
    }

    /* Leer valor actual para poder restaurarlo después (opcional). */
    /* Nota: /dev/cpu_dma_latency es write-only en la mayoría de kernels.
     * El kernel restaura automáticamente al cerrar el fd. */

    /* Escribir 0 para desactivar C-states profundos (latencia = 0 ns). */
    uint32_t zero = 0;
    ssize_t written = write(fd, &zero, sizeof(zero));
    if (written != (ssize_t)sizeof(zero)) {
        close(fd);
        return ERROR_IO;
    }

    handle->fd = fd;
    return SUCCESS;
}

void power_dma_latency_unlock(power_dma_latency_handle_t* handle) {
    if (!handle || handle->fd < 0) {
        return;
    }
    /* Cerrar el fd restaura la latencia anterior automáticamente en el kernel. */
    close(handle->fd);
    handle->fd = -1;
}

uint32_t power_dma_latency_current_ns(void) {
    /* /dev/cpu_dma_latency es write-only. No hay forma estándar de leer
     * el valor actual. Devolvemos 0 (desconocido/sin límite). */
    (void)open("/dev/cpu_dma_latency", O_RDONLY);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Governor de frecuencia                                                    */
/* ------------------------------------------------------------------------- */

static bool write_governor_to_cpu(unsigned int cpu, const char* governor) {
    char path[256];
    snprintf(path, sizeof(path),
             "/sys/devices/system/cpu/cpu%u/cpufreq/scaling_governor", cpu);

    FILE* fp = fopen(path, "w");
    if (!fp) {
        return false;
    }
    bool ok = (fprintf(fp, "%s", governor) > 0);
    fclose(fp);
    return ok;
}

static const char* read_governor_cpu0(void) {
    static char buf[64];
    FILE* fp = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "r");
    if (!fp) {
        return "unknown";
    }
    if (fgets(buf, sizeof(buf), fp)) {
        size_t n = strlen(buf);
        if (n > 0 && buf[n-1] == '\n') buf[n-1] = '\0';
        fclose(fp);
        return buf;
    }
    fclose(fp);
    return "unknown";
}

status_t power_set_governor(const char* governor) {
    if (!governor) {
        return ERROR_INVALID;
    }

    /* Validar governor conocido. */
    const char* valid[] = { "performance", "powersave", "schedutil", "ondemand", "conservative", "userspace" };
    bool known = false;
    for (size_t i = 0; i < sizeof(valid)/sizeof(valid[0]); i++) {
        if (strcmp(governor, valid[i]) == 0) {
            known = true;
            break;
        }
    }
    if (!known) {
        return ERROR_INVALID;
    }

    /* Obtener CPUs online. */
    int max_cpu = sysconf(_SC_NPROCESSORS_CONF);
    if (max_cpu < 1) max_cpu = 1;

    bool any_ok = false;
    for (int cpu = 0; cpu < max_cpu; cpu++) {
        char online_path[128];
        snprintf(online_path, sizeof(online_path), "/sys/devices/system/cpu/cpu%d/online", cpu);
        FILE* fp = fopen(online_path, "r");
        bool online = true;
        if (fp) {
            int val;
            if (fscanf(fp, "%d", &val) == 1) online = (val != 0);
            fclose(fp);
        }
        if (!online) continue;

        if (write_governor_to_cpu((unsigned)cpu, governor)) {
            any_ok = true;
        }
    }

    return any_ok ? SUCCESS : ERROR_NOTSUP;
}

const char* power_get_governor(void) {
    return read_governor_cpu0();
}

/* ------------------------------------------------------------------------- */
/* Desactivar turbo boost                                                    */
/* ------------------------------------------------------------------------- */

status_t power_disable_turbo(void) {
    /* Intel pstate */
    FILE* fp = fopen("/sys/devices/system/cpu/intel_pstate/no_turbo", "w");
    if (fp) {
        fprintf(fp, "1");
        fclose(fp);
        return SUCCESS;
    }

    /* AMD pstate */
    fp = fopen("/sys/devices/system/cpu/amd_pstate/no_turbo", "w");
    if (fp) {
        fprintf(fp, "1");
        fclose(fp);
        return SUCCESS;
    }

    /* Genérico cpufreq boost */
    fp = fopen("/sys/devices/system/cpu/cpufreq/boost", "w");
    if (fp) {
        fprintf(fp, "0");
        fclose(fp);
        return SUCCESS;
    }

    return ERROR_NOTSUP;
}

/* ------------------------------------------------------------------------- */
/* Verificación de throttling RT                                             */
/* ------------------------------------------------------------------------- */

bool power_rt_throttling_active(void) {
    FILE* fp = fopen("/proc/sys/kernel/sched_rt_runtime_us", "r");
    if (!fp) {
        return true;  /* Asumimos seguro si no se puede leer */
    }
    long val = -1;
    if (fscanf(fp, "%ld", &val) == 1) {
        fclose(fp);
        return val > 0;  /* >0 significa throttling activo (ej: 950000) */
    }
    fclose(fp);
    return true;
}

/* ------------------------------------------------------------------------- */
/* Cálculo de hilos RT seguros                                               */
/* ------------------------------------------------------------------------- */

uint32_t power_max_safe_rt_threads(uint32_t total_cpus, uint32_t isolated_count) {
    if (total_cpus < 3) {
        return 1;  /* Mínimo 1 hilo en sistemas muy pequeños */
    }

    /* Reservar al menos 2 CPUs para el OS (housekeeping, RCU, SSH, etc.). */
    uint32_t max_rt = total_cpus >= 3 ? total_cpus - 2 : 1;

    /* No más hilos RT que CPUs aisladas disponibles. */
    if (isolated_count > 0 && isolated_count < max_rt) {
        max_rt = isolated_count;
    }

    return max_rt;
}