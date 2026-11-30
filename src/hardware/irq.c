#include "irq.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sched.h>

/* ------------------------------------------------------------------------- */
/* Tabla de IRQs                                                             */
/* ------------------------------------------------------------------------- */

static bool read_line(FILE* fp, char* buf, size_t len) {
    if (!fgets(buf, (int)len, fp)) {
        return false;
    }
    size_t n = strlen(buf);
    if (n > 0 && buf[n - 1] == '\n') {
        buf[n - 1] = '\0';
    }
    return true;
}

static bool is_timer_irq(const char* name) {
    /* IRQs de temporizador/reloj que NO deben moverse. */
    static const char* timer_irqs[] = {
        "LOC", "TIMER", "PMI", "IPI", "RES", "CAL", "TLB", "TRM",
        "THR", "MCE", "MCP", "HYP", "HYPV", "ERR", "VRT", "SBA", "SMI",
        "SPURIOUS", "RTC", "HPET", "HRTIMER", "SCHED"
    };
    for (size_t i = 0; i < sizeof(timer_irqs) / sizeof(timer_irqs[0]); i++) {
        if (strcmp(name, timer_irqs[i]) == 0) {
            return true;
        }
        /* Prefijos comunes: "TIMER", "LOC", etc. */
        if (strncmp(name, timer_irqs[i], strlen(timer_irqs[i])) == 0) {
            return true;
        }
    }
    return false;
}

status_t irq_table_init(irq_table_t* table) {
    if (!table) {
        return ERROR_INVALID;
    }
    memset(table, 0, sizeof(*table));

    FILE* fp = fopen("/proc/interrupts", "r");
    if (!fp) {
        return ERROR_IO;
    }

    char line[1024];
    /* Primera línea: encabezado con CPUs. */
    if (!read_line(fp, line, sizeof(line))) {
        fclose(fp);
        return ERROR_IO;
    }

    /* Contar CPUs en encabezado. */
    int num_cpus = 0;
    char* tok = strtok(line, " \t");
    while (tok) {
        int cpu;
        if (sscanf(tok, "CPU%d", &cpu) == 1) {
            num_cpus++;
        }
        tok = strtok(NULL, " \t");
    }
    if (num_cpus <= 0) {
        num_cpus = sysconf(_SC_NPROCESSORS_CONF);
        if (num_cpus <= 0) num_cpus = 1;
    }

    table->capacity = 256;
    table->irqs = (irq_info_t*)calloc(table->capacity, sizeof(irq_info_t));
    if (!table->irqs) {
        fclose(fp);
        return ERROR_MEMORY;
    }

    /* Parsear cada línea de IRQ. */
    while (read_line(fp, line, sizeof(line))) {
        if (line[0] == '\0' || line[0] == '#') continue;

        char* p = line;
        while (*p == ' ' || *p == '\t') p++;

        /* Número de IRQ. */
        char* endptr;
        long irq = strtol(p, &endptr, 10);
        if (endptr == p || irq < 0) {
            continue;
        }
        p = endptr;

        /* Contadores por CPU (saltamos). */
        for (int i = 0; i < num_cpus; i++) {
            while (*p == ' ' || *p == '\t') p++;
            strtol(p, &endptr, 10);
            p = endptr;
        }

        /* Nombre del IRQ (puede contener espacios, p.ej. "eth0-TxRx-0"). */
        while (*p == ' ' || *p == '\t') p++;
        char name[64] = {0};
        size_t name_len = 0;
        while (*p && *p != ' ' && *p != '\t' && name_len < sizeof(name) - 1) {
            name[name_len++] = *p++;
        }
        name[name_len] = '\0';

        /* Leer afinidad actual desde /proc/irq/N/smp_affinity. */
        cpu_set_t affinity;
        CPU_ZERO(&affinity);
        char affinity_path[128];
        snprintf(affinity_path, sizeof(affinity_path), "/proc/irq/%ld/smp_affinity", irq);
        FILE* afp = fopen(affinity_path, "r");
        if (afp) {
            char affinity_str[256];
            if (fgets(affinity_str, sizeof(affinity_str), afp)) {
                /* Formato hex: "f" o "00000000,0000000f" para > 32 CPUs. */
                unsigned long mask = strtoul(affinity_str, NULL, 16);
                for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
                    if (mask & (1UL << cpu)) {
                        CPU_SET(cpu, &affinity);
                    }
                }
            }
            fclose(afp);
        }

        /* Leer contador total de interrupciones (suma de todas las CPUs). */
        uint64_t total_count = 0;
        p = line;
        while (*p == ' ' || *p == '\t') p++;
        strtol(p, &endptr, 10); /* IRQ number */
        p = endptr;
        for (int i = 0; i < num_cpus; i++) {
            while (*p == ' ' || *p == '\t') p++;
            total_count += (uint64_t)strtoull(p, &endptr, 10);
            p = endptr;
        }

        /* Guardar en tabla. */
        if (table->count >= table->capacity) {
            table->capacity *= 2;
            irq_info_t* new_irqs = (irq_info_t*)realloc(table->irqs,
                                                        table->capacity * sizeof(irq_info_t));
            if (!new_irqs) break;
            table->irqs = new_irqs;
        }

        irq_info_t* entry = &table->irqs[table->count++];
        entry->irq = (int)irq;
        snprintf(entry->name, sizeof(entry->name), "%s", name);
        entry->affinity = affinity;
        entry->count = total_count;
    }

    fclose(fp);
    return SUCCESS;
}

void irq_table_destroy(irq_table_t* table) {
    if (!table || !table->irqs) {
        return;
    }
    free(table->irqs);
    table->irqs = NULL;
    table->count = 0;
    table->capacity = 0;
}

status_t irq_set_affinity(int irq, const cpu_set_t* target_affinity) {
    if (!target_affinity || irq < 0) {
        return ERROR_INVALID;
    }

    char path[128];
    snprintf(path, sizeof(path), "/proc/irq/%d/smp_affinity", irq);

    /* Convertir cpu_set_t a máscara hex. */
    unsigned long mask = 0;
    for (int cpu = 0; cpu < CPU_SETSIZE && cpu < 64; cpu++) {
        if (CPU_ISSET(cpu, target_affinity)) {
            mask |= (1UL << cpu);
        }
    }

    FILE* fp = fopen(path, "w");
    if (!fp) {
        if (errno == EACCES || errno == EPERM) {
            return ERROR_NOTSUP;
        }
        return ERROR_IO;
    }

    int written = fprintf(fp, "%lx", mask);
    fclose(fp);

    return (written > 0) ? SUCCESS : ERROR_IO;
}

status_t irq_get_affinity(int irq, cpu_set_t* out_affinity) {
    if (!out_affinity || irq < 0) {
        return ERROR_INVALID;
    }

    CPU_ZERO(out_affinity);
    char path[128];
    snprintf(path, sizeof(path), "/proc/irq/%d/smp_affinity", irq);

    FILE* fp = fopen(path, "r");
    if (!fp) {
        return ERROR_IO;
    }

    char buf[256];
    if (fgets(buf, sizeof(buf), fp)) {
        unsigned long mask = strtoul(buf, NULL, 16);
        for (int cpu = 0; cpu < CPU_SETSIZE && cpu < 64; cpu++) {
            if (mask & (1UL << cpu)) {
                CPU_SET(cpu, out_affinity);
            }
        }
    }
    fclose(fp);
    return SUCCESS;
}

uint32_t irq_move_away_from_isolated(const irq_table_t* table,
                                     const cpu_set_t* isolated) {
    if (!table || !isolated) {
        return 0;
    }

    uint32_t moved = 0;

    /* Calcular CPUs NO aisladas (destino). */
    cpu_set_t target;
    CPU_ZERO(&target);
    int online = sysconf(_SC_NPROCESSORS_CONF);
    if (online < 1) online = 1;
    for (int cpu = 0; cpu < online && cpu < CPU_SETSIZE; cpu++) {
        if (!CPU_ISSET(cpu, isolated)) {
            CPU_SET(cpu, &target);
        }
    }

    /* Si todas las CPUs están aisladas, no hay a dónde mover. */
    if (CPU_COUNT(&target) == 0) {
        return 0;
    }

    for (uint32_t i = 0; i < table->count; i++) {
        const irq_info_t* irq = &table->irqs[i];

        /* Saltar IRQs de temporizador/reloj. */
        if (is_timer_irq(irq->name)) {
            continue;
        }

        /* Verificar si el IRQ actual se ejecuta en alguna CPU aislada. */
        bool on_isolated = false;
        for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
            if (CPU_ISSET(cpu, &irq->affinity) && CPU_ISSET(cpu, isolated)) {
                on_isolated = true;
                break;
            }
        }

        if (on_isolated) {
            if (irq_set_affinity(irq->irq, &target) == SUCCESS) {
                moved++;
            }
        }
    }

    return moved;
}

void irq_table_print(const irq_table_t* table) {
    if (!table) {
        return;
    }

    printf("IRQ  Nombre                    Afinidad  Count\n");
    printf("---  ------------------------  --------  --------\n");

    for (uint32_t i = 0; i < table->count; i++) {
        const irq_info_t* irq = &table->irqs[i];

        char affinity_str[256] = {0};  /* Increased buffer size */
        bool first = true;
        int cpu_count = 0;
        for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
            if (CPU_ISSET(cpu, &irq->affinity)) {
                if (!first) strcat(affinity_str, ",");
                char tmp[16];
                snprintf(tmp, sizeof(tmp), "%d", cpu);
                strcat(affinity_str, tmp);
                first = false;
                cpu_count++;
                if (cpu_count > 32) {  /* Limit to prevent huge strings */
                    strcat(affinity_str, "...");
                    break;
                }
            }
        }
        if (affinity_str[0] == '\0') {
            strcpy(affinity_str, "none");
        }

        printf("%-4d  %-24s  %-8s  %lu\n",
               irq->irq, irq->name, affinity_str, (unsigned long)irq->count);
    }
}

/* ------------------------------------------------------------------------- */
/* Detección de SMI                                                          */
/* ------------------------------------------------------------------------- */

static bool try_read_msr_smi(uint64_t* out_count) {
#if defined(__x86_64__) && defined(__NR_ioctl)
    /* MSR_SMI_COUNT = 0x34. Requiere módulo kernel 'msr' cargado
     * y permisos de root (CAP_SYS_RAWIO). */
    int fd = open("/dev/cpu/0/msr", O_RDONLY);
    if (fd < 0) {
        return false;
    }
    /* Buscar MSR 0x34 en todos los CPUs? Simplificación: solo CPU 0. */
    if (lseek(fd, 0x34, SEEK_SET) != 0x34) {
        close(fd);
        return false;
    }
    uint64_t val;
    if (read(fd, &val, sizeof(val)) != sizeof(val)) {
        close(fd);
        return false;
    }
    close(fd);
    *out_count = val;
    return true;
#else
    (void)out_count;
    return false;
#endif
}

static bool try_read_acpi_smi(uint64_t* out_count) {
    FILE* fp = fopen("/sys/firmware/acpi/interrupts/smi", "r");
    if (!fp) {
        return false;
    }
    char buf[64];
    if (!fgets(buf, sizeof(buf), fp)) {
        fclose(fp);
        return false;
    }
    fclose(fp);
    *out_count = strtoull(buf, NULL, 10);
    return true;
}

status_t smi_init(smi_info_t* info) {
    if (!info) {
        return ERROR_INVALID;
    }
    memset(info, 0, sizeof(*info));

    info->msr_available = try_read_msr_smi(&info->smi_count);
    if (!info->msr_available) {
        info->acpi_available = try_read_acpi_smi(&info->smi_count);
    }
    return SUCCESS;
}

status_t smi_read(smi_info_t* info) {
    if (!info) {
        return ERROR_INVALID;
    }

    uint64_t prev = info->smi_count;

    if (info->msr_available) {
        uint64_t val;
        if (try_read_msr_smi(&val)) {
            info->smi_count = val;
            info->smi_count_delta = (val > prev) ? (val - prev) : 0;
            return SUCCESS;
        }
    }
    if (info->acpi_available) {
        uint64_t val;
        if (try_read_acpi_smi(&val)) {
            info->smi_count = val;
            info->smi_count_delta = (val > prev) ? (val - prev) : 0;
            return SUCCESS;
        }
    }

    return ERROR_NOTSUP;
}

void smi_print(const smi_info_t* info) {
    if (!info) {
        return;
    }
    printf("[libtuxwarp] SMI: total=%lu delta=%lu msr=%s acpi=%s\n",
           (unsigned long)info->smi_count,
           (unsigned long)info->smi_count_delta,
           info->msr_available ? "yes" : "no",
           info->acpi_available ? "yes" : "no");
}

/* ------------------------------------------------------------------------- */
/* Monitor de DRAM refresh                                                   */
/* ------------------------------------------------------------------------- */

void dram_refresh_monitor_init(dram_refresh_monitor_t* m) {
    if (!m) return;
    m->estimated_period_ns = 64000000000ULL; /* 64 ms típico */
    m->last_refresh_estimate_ns = 0;
}

bool dram_refresh_monitor_check(const dram_refresh_monitor_t* m,
                                uint64_t timestamp_ns) {
    if (!m) return false;

    /* Heurística simple: cada 64ms hay un refresh.
     * Sin conocer la fase exacta, no podemos predecir con precisión.
     * Esta función se usa para correlacionar picos observados. */
    uint64_t period = m->estimated_period_ns;
    uint64_t phase = timestamp_ns % period;

    /* Ventana de ~100µs alrededor del refresh teórico. */
    return (phase < 100000ULL) || (phase > period - 100000ULL);
}