/*
 * net_backend.c — Sonda y selección de backend de acceso al kernel.
 *
 * Implementa el contrato de net_backend.h. Todas las rutas de detección se
 * ejecutan en la fase de APERTURA del puerto (inicialización), nunca por trama.
 * La selección y la degradación son puramente aritméticas (sin IO, sin
 * asignación dinámica), por lo que pueden invocarse en cualquier momento.
 *
 * IMPACTO EN WCET: nulo en el datapath. Las funciones de selección son O(1).
 */
#include "net_backend.h"
#include "tux_platform.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <sys/utsname.h>

#if TUX_PLATFORM_LINUX
    #include <sys/socket.h>
    #include <sys/stat.h>
    #include <dirent.h>
    #include <netinet/in.h>
    #include <linux/if_ether.h>
#endif

#if TUX_PLATFORM_APPLE
    #include <fcntl.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* AF_XDP no siempre está en las cabeceras del compilador: valor estable de Linux. */
#ifndef AF_XDP
#define AF_XDP 44
#endif

/* ================================================================== */
/* Nombre y máscaras                                                   */
/* ================================================================== */

const char* tux_net_backend_name(tux_net_backend_t backend) {
    switch (backend) {
        case TUX_NET_BACKEND_DPDK_UIO:  return "dpdk-uio";
        case TUX_NET_BACKEND_AF_XDP:    return "af_xdp";
        case TUX_NET_BACKEND_AF_PACKET: return "af_packet";
        case TUX_NET_BACKEND_BPF:       return "bpf";
        case TUX_NET_BACKEND_NONE:      return "none";
        default:                        return "net_backend_unknown";
    }
}

uint32_t tux_net_backend_supported_mask(void) {
#if TUX_PLATFORM_LINUX
    return (uint32_t)(TUX_NET_BIT(TUX_NET_BACKEND_DPDK_UIO) |
                      TUX_NET_BIT(TUX_NET_BACKEND_AF_XDP)   |
                      TUX_NET_BIT(TUX_NET_BACKEND_AF_PACKET));
#elif TUX_PLATFORM_APPLE
    return (uint32_t)TUX_NET_BIT(TUX_NET_BACKEND_BPF);
#else
    return 0u;
#endif
}

/* ================================================================== */
/* Disponibilidad y selección (O(1))                                   */
/* ================================================================== */

bool tux_net_backend_available(const tux_net_backends_t* avail,
                               tux_net_backend_t b) {
    if (avail == NULL) {
        return false;
    }
    switch (b) {
        case TUX_NET_BACKEND_DPDK_UIO:  return avail->dpdk_uio;
        case TUX_NET_BACKEND_AF_XDP:    return avail->af_xdp;
        case TUX_NET_BACKEND_AF_PACKET: return avail->af_packet;
        case TUX_NET_BACKEND_BPF:       return avail->bpf;
        default:                        return false;
    }
}

tux_net_backend_t tux_net_backend_select(const tux_net_backends_t* avail,
                                         uint32_t supported) {
    if (avail == NULL) {
        return TUX_NET_BACKEND_NONE;
    }
    /* Recorrido por eficiencia descendente; tabla fija (sin bucles variables). */
    static const tux_net_backend_t order[TUX_NET_BACKEND_COUNT - 1] = {
        TUX_NET_BACKEND_DPDK_UIO,
        TUX_NET_BACKEND_AF_XDP,
        TUX_NET_BACKEND_AF_PACKET,
        TUX_NET_BACKEND_BPF,
    };
    for (size_t i = 0; i < (size_t)(TUX_NET_BACKEND_COUNT - 1); i++) {
        tux_net_backend_t b = order[i];
        if ((supported & TUX_NET_BIT(b)) != 0u && tux_net_backend_available(avail, b)) {
            return b;
        }
    }
    return TUX_NET_BACKEND_NONE;
}

tux_net_backend_t tux_net_backend_degrade(const tux_net_backends_t* avail,
                                          uint32_t supported,
                                          tux_net_backend_t preferred) {
    if (avail == NULL) {
        return TUX_NET_BACKEND_NONE;
    }
    /* Tabla fija ordenada por eficiencia DESCENDENTE (índice 0 = mejor). */
    static const tux_net_backend_t order[TUX_NET_BACKEND_COUNT - 1] = {
        TUX_NET_BACKEND_DPDK_UIO,
        TUX_NET_BACKEND_AF_XDP,
        TUX_NET_BACKEND_AF_PACKET,
        TUX_NET_BACKEND_BPF,
    };
    /* Si hay preferido, se saltan todos los backends MEJORES que él: la
     * degradación NUNCA asciende, solo desciende en eficiencia. */
    bool skip_until_preferred = (preferred != TUX_NET_BACKEND_NONE);
    for (size_t i = 0; i < (size_t)(TUX_NET_BACKEND_COUNT - 1); i++) {
        tux_net_backend_t cand = order[i];
        if (skip_until_preferred) {
            if (cand != preferred) {
                continue;
            }
            skip_until_preferred = false;   /* a partir de aquí sí se considera */
        }
        if ((supported & TUX_NET_BIT(cand)) != 0u && tux_net_backend_available(avail, cand)) {
            return cand;
        }
    }
    return TUX_NET_BACKEND_NONE;
}

/* ================================================================== */
/* Sondas específicas de plataforma                                    */
/* ================================================================== */

#if TUX_PLATFORM_LINUX

/* ¿Existe al menos una NIC ligada a vfio-pci/uio_pci_generic? */
static bool net_backend_dpdk_bound(void) {
    static const char* const drivers[2] = {
        "/sys/bus/pci/drivers/vfio-pci",
        "/sys/bus/pci/drivers/uio_pci_generic",
    };
    for (size_t i = 0; i < 2u; i++) {
        DIR* d = opendir(drivers[i]);
        if (d == NULL) {
            continue;
        }
        bool found = false;
        struct dirent* e;
        while ((e = readdir(d)) != NULL) {
            /* Los dispositivos ligados aparecen como enlaces "0000:bb:dd.f". */
            if (strncmp(e->d_name, "0000:", 5) == 0) {
                found = true;
                break;
            }
        }
        closedir(d);
        if (found) {
            return true;
        }
    }
    return false;
}

/* ¿Hay hugepages reservadas? (HugePages_Total > 0 o nr_hugepages > 0). */
static bool net_backend_hugepages(void) {
    FILE* f = fopen("/proc/meminfo", "r");
    if (f != NULL) {
        char line[160];
        bool found = false;
        while (fgets(line, (int)sizeof(line), f) != NULL) {
            if (strncmp(line, "HugePages_Total:", 16) == 0) {
                long v = 0;
                if (sscanf(line + 16, "%ld", &v) == 1 && v > 0) {
                    found = true;
                }
                break;
            }
        }
        (void)fclose(f);
        if (found) {
            return true;
        }
    }
    f = fopen("/proc/sys/vm/nr_hugepages", "r");
    if (f == NULL) {
        return false;
    }
    long v = 0;
    bool ok = (fscanf(f, "%ld", &v) == 1) && (v > 0);
    (void)fclose(f);
    return ok;
}

/* ¿La interfaz cuelga de un bus PCI nativo (apto para vfio/uio)? */
static bool net_backend_is_pci(const char* ifname) {
    char path[256];
    int n = snprintf(path, sizeof(path), "/sys/class/net/%s/device", ifname);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return false;
    }
    char real[PATH_MAX];
    if (realpath(path, real) == NULL) {
        return false;
    }
    return strstr(real, "/pci") != NULL;
}

/* AF_XDP: kernel >= 4.18 y socket(AF_XDP) utilizable. */
static bool net_backend_probe_af_xdp(uint32_t kernel_major, uint32_t kernel_minor) {
    bool kernel_ok = (kernel_major > 4u) ||
                     (kernel_major == 4u && kernel_minor >= 18u);
    if (!kernel_ok) {
        return false;
    }
    int fd = socket(AF_XDP, SOCK_RAW, 0);
    if (fd >= 0) {
        (void)close(fd);
        return true;
    }
    /* EPERM/EACCES: la capacidad está en el kernel pero faltan privilegios. */
    return (errno == EPERM || errno == EACCES);
}

static bool net_backend_probe_af_packet(void) {
    /* AF_PACKET es una capacidad del kernel de Linux; su uso real exige
     * CAP_NET_RAW, que se valida en la apertura del puerto. */
    return true;
}

#elif TUX_PLATFORM_APPLE

/* BPF: ¿se puede abrir un descriptor /dev/bpf*? */
static bool net_backend_probe_bpf(void) {
    static const char* const nodes[2] = { "/dev/bpf0", "/dev/bpf" };
    for (size_t i = 0; i < 2u; i++) {
        int fd = open(nodes[i], O_RDWR);
        if (fd >= 0) {
            (void)close(fd);
            return true;
        }
    }
    return false;
}

#endif /* plataforma */

/* ================================================================== */
/* API pública: tux_net_backend_probe()                                */
/* ================================================================== */

int tux_net_backend_probe(const char* ifname, tux_net_backends_t* out) {
    if (ifname == NULL || ifname[0] == '\0' || out == NULL) {
        return -1;
    }

    memset(out, 0, sizeof(*out));

    /* Versión del kernel en ejecución (informativa / puertas de capacidad). */
    uint32_t kmajor = 0u;
    uint32_t kminor = 0u;
    struct utsname u;
    if (uname(&u) == 0) {
        unsigned a = 0u, b = 0u;
        if (sscanf(u.release, "%u.%u", &a, &b) >= 1) {
            kmajor = a;
            kminor = b;
        }
    }
    out->kernel_major = kmajor;

#if TUX_PLATFORM_LINUX
    out->af_packet = net_backend_probe_af_packet();
    out->af_xdp    = net_backend_probe_af_xdp(kmajor, kminor);

    out->dpdk_libs = tux_dpdk_available();
    out->hugepages = net_backend_hugepages();
    out->dpdk_bound = net_backend_dpdk_bound();
    out->is_pci     = net_backend_is_pci(ifname);

    /* DPDK utilizable: librerías presentes + hugepages + NIC PCI. El enlace a
     * vfio-pci/uio_pci_generic es un paso de despliegue del operador. */
    out->dpdk_uio = out->dpdk_libs && out->hugepages && out->is_pci;

#elif TUX_PLATFORM_APPLE
    out->bpf = net_backend_probe_bpf();
    (void)kminor;
#else
    (void)kminor;
#endif

    return 0;
}
