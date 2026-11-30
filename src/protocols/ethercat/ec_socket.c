/*
 * ec_socket.c — Capa de socket de tiempo real del maestro EtherCAT.
 *
 * Abre interfaces Ethernet crudas (EtherType 0x88A4) listas para un ciclo
 * determinista. El mecanismo de acceso al kernel se ELIGE de forma óptima y
 * con degradación ordenada mediante la capa unificada `net_backend.h`:
 *
 *   Linux
 *     1. DPDK / UIO   poll-mode puro sin kernel (si está instalado y la NIC
 *                     está ligada a vfio-pci/uio_pci_generic con hugepages).
 *     2. AF_PACKET    socket crudo universal (CAP_NET_RAW), con
 *                     `PACKET_QDISC_BYPASS`, prioridad de socket y modo
 *                     promiscuo + difusión.
 *   Apple / macOS
 *     3. BPF          `/dev/bpf*` (única vía nativa en C para tramas crudas).
 *
 * Si el método preferido no se puede abrir, la capa DESCIENDE al siguiente más
 * eficiente disponible; nunca asciende. La sonda y la selección se ejecutan en
 * la APERTURA del puerto (inicialización), no en el camino caliente.
 *
 * No hay asignaciones dinámicas: el maestro aporta los búferes.
 *
 * IMPACTO EN WCET
 *   - DPDK: `rte_eth_tx_burst`/`rte_eth_rx_burst` sobre mbufs preasignados
 *     (mínimo alcanzable en Linux).
 *   - AF_PACKET: un `send()` y `recv()` con `poll()` acotado por trama.
 *   - BPF: un `write()` y `poll()`+`read()`+`memcpy` acotado por trama.
 */
#include "ec_internal.h"

#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <ifaddrs.h>
#if TUX_PLATFORM_LINUX
#include <linux/if_packet.h>
#include <linux/if_ether.h>
#endif
#if TUX_PLATFORM_APPLE
#include <net/if_dl.h>
#endif

/* ------------------------------------------------------------------ */
/* Reloj monotónico (común a todas las plataformas)                    */
/* ------------------------------------------------------------------ */

uint64_t ec_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)(ts.tv_nsec / 1000);
}

int64_t ec_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000ll + (int64_t)ts.tv_nsec;
}

/* ------------------------------------------------------------------ */
/* Utilidades de interfaz                                              */
/* ------------------------------------------------------------------ */

/*
 * Lee la dirección MAC de `ifname` sin abrir el datapath. En Linux usa
 * SIOCGIFHWADDR; en Darwin recorre getifaddrs() buscando el enlace AF_LINK.
 * Devuelve 0 en éxito, -1 si no se puede obtener.
 */
static int ec_read_mac(const char* ifname, uint8_t mac[6]) {
#if TUX_PLATFORM_LINUX
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -1;
    }
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    if (strlen(ifname) >= IFNAMSIZ) {
        (void)close(fd);
        return -1;
    }
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    int rc = ioctl(fd, SIOCGIFHWADDR, &ifr);
    (void)close(fd);
    if (rc < 0) {
        return -1;
    }
    memcpy(mac, ifr.ifr_hwaddr.sa_data, 6);
    return 0;
#else
    struct ifaddrs* list = NULL;
    if (getifaddrs(&list) != 0 || list == NULL) {
        return -1;
    }
    int rc = -1;
    for (struct ifaddrs* it = list; it != NULL; it = it->ifa_next) {
        if (it->ifa_addr == NULL || it->ifa_addr->sa_family != AF_LINK) {
            continue;
        }
        if (strcmp(it->ifa_name, ifname) != 0) {
            continue;
        }
        const struct sockaddr_dl* sdl = (const struct sockaddr_dl*)it->ifa_addr;
        if (sdl->sdl_alen >= 6) {
            memcpy(mac, LLADDR(sdl), 6);
            rc = 0;
        }
        break;
    }
    freeifaddrs(list);
    return rc;
#endif
}

#if TUX_PLATFORM_LINUX
static bool ec_interface_is_up(const char* ifname) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return false;
    }
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    bool up = false;
    if (ioctl(fd, SIOCGIFFLAGS, &ifr) == 0) {
        up = (ifr.ifr_flags & IFF_UP) != 0;
    }
    close(fd);
    return up;
}
#endif
#if TUX_PLATFORM_APPLE
static bool ec_interface_is_up(const char* ifname) {
    struct ifaddrs* list = NULL;
    if (getifaddrs(&list) != 0 || list == NULL) {
        return false;
    }
    bool up = false;
    for (struct ifaddrs* it = list; it != NULL; it = it->ifa_next) {
        if (it->ifa_addr == NULL) {
            continue;
        }
        if (strcmp(it->ifa_name, ifname) == 0) {
            up = (it->ifa_flags & IFF_UP) != 0;
            break;
        }
    }
    freeifaddrs(list);
    return up;
}
#endif

/* ------------------------------------------------------------------ */
/* Apertura de un enlace crudo (Linux: AF_PACKET)                      */
/* ------------------------------------------------------------------ */

#if TUX_PLATFORM_LINUX
static int ec_open_af_packet(const char* ifname, int* ifindex_out, uint8_t mac[6]) {
    if (ifname == NULL || ifname[0] == '\0') {
        return -1;
    }
    unsigned ifindex = if_nametoindex(ifname);
    if (ifindex == 0u) {
        return -1;
    }

    int fd = socket(AF_PACKET, SOCK_RAW, htons((uint16_t)EC_ETHERTYPE));
    if (fd < 0) {
        return -1;
    }

    struct sockaddr_ll addr;
    memset(&addr, 0, sizeof(addr));
    addr.sll_family = AF_PACKET;
    addr.sll_protocol = htons((uint16_t)EC_ETHERTYPE);
    addr.sll_ifindex = (int)ifindex;
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    if (ec_read_mac(ifname, mac) != 0) {
        close(fd);
        return -1;
    }

    /* Modo promiscuo: imprescindible para capturar la trama de retorno. */
    struct packet_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.mr_ifindex = (int)ifindex;
    mreq.mr_type = PACKET_MR_PROMISC;
    (void)setsockopt(fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

    /* Suscripción a difusión (las tramas EtherCAT van a FF:FF:…). */
    memset(&mreq, 0, sizeof(mreq));
    mreq.mr_ifindex = (int)ifindex;
    mreq.mr_type = PACKET_MR_MULTICAST;
    mreq.mr_alen = 6;
    memset(mreq.mr_address, 0xFF, 6);
    (void)setsockopt(fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

    /* Eludir la disciplina de colas: menos latencia y jitter. */
    int bypass = 1;
    (void)setsockopt(fd, SOL_PACKET, PACKET_QDISC_BYPASS, &bypass, sizeof(bypass));

    /* Prioridad de socket alta (afecta a la selección de cola). */
    int prio = 6;
    (void)setsockopt(fd, SOL_SOCKET, SO_PRIORITY, &prio, sizeof(prio));

    *ifindex_out = (int)ifindex;
    return fd;
}
#endif /* TUX_PLATFORM_LINUX */

/* ------------------------------------------------------------------ */
/* Selección de backend y apertura del datapath                        */
/* ------------------------------------------------------------------ */

/* Backends que ESTA capa de socket sabe explotar, por plataforma. */
static uint32_t ec_supported_mask(void) {
#if TUX_PLATFORM_LINUX
    return (uint32_t)(TUX_NET_BIT(TUX_NET_BACKEND_DPDK_UIO) |
                      TUX_NET_BIT(TUX_NET_BACKEND_AF_PACKET));
#elif TUX_PLATFORM_APPLE
    return (uint32_t)TUX_NET_BIT(TUX_NET_BACKEND_BPF);
#else
    return 0u;
#endif
}

#if TUX_PLATFORM_LINUX
/*
 * Abre un enlace Linux (DPDK/UIO preferido, AF_PACKET como suelo) con
 * degradación ordenada. `redundant` selecciona el juego de campos del puerto.
 */
static status_t ec_open_link(ec_port_t* port, const char* ifname, bool redundant) {
    int*            fd_p     = redundant ? &port->fd_red      : &port->fd;
    int*            ifidx_p  = redundant ? &port->ifindex_red : &port->ifindex;
    uint8_t*        mac_p    = redundant ? port->mac_red      : port->mac;
    char*           name_p   = redundant ? port->red_ifname   : port->ifname;
    tux_dpdk_dev_t* dpdk_p   = redundant ? &port->dpdk_red    : &port->dpdk;

    if (ec_read_mac(ifname, mac_p) != 0) {
        return ERROR_IO;
    }

    /* Sonda del conjunto de backends utilizables en esta interfaz. */
    tux_net_backends_t avail;
    if (tux_net_backend_probe(ifname, &avail) != 0) {
        memset(&avail, 0, sizeof(avail));
    }
    if (!redundant) {
        port->avail = avail;
    }

    /* Selección del más eficiente y apertura con degradación si falla. */
    uint32_t mask      = ec_supported_mask();
    uint32_t remaining = mask;
    for (tux_net_backend_t b = tux_net_backend_select(&avail, remaining);
         b != TUX_NET_BACKEND_NONE;
         b = tux_net_backend_select(&avail, remaining)) {

        if (b == TUX_NET_BACKEND_DPDK_UIO) {
            if (tux_dpdk_open(dpdk_p, ifname, mac_p, 0u) == 0) {
                *fd_p = -1;
                strncpy(name_p, ifname, IF_NAMESIZE - 1);
                if (!redundant) {
                    port->backend = b;
                }
                return SUCCESS;
            }
        } else {  /* TUX_NET_BACKEND_AF_PACKET */
            int ifidx = 0;
            int fd = ec_open_af_packet(ifname, &ifidx, mac_p);
            if (fd >= 0) {
                *fd_p    = fd;
                *ifidx_p = ifidx;
                strncpy(name_p, ifname, IF_NAMESIZE - 1);
                if (!redundant) {
                    port->backend = TUX_NET_BACKEND_AF_PACKET;
                }
                return SUCCESS;
            }
        }
        remaining &= ~TUX_NET_BIT(b);   /* descarta el backend fallido */
    }
    return ERROR_IO;
}
#endif /* TUX_PLATFORM_LINUX */

#if TUX_PLATFORM_APPLE
/*
 * Abre un enlace macOS mediante BPF (/dev/bpf*). Es el método más efectivo
 * disponible en XNU para tramas Ethernet crudas.
 */
static status_t ec_open_link(ec_port_t* port, const char* ifname, bool redundant) {
    int*           fd_p    = redundant ? &port->fd_red      : &port->fd;
    int*           ifidx_p = redundant ? &port->ifindex_red : &port->ifindex;
    uint8_t*       mac_p   = redundant ? port->mac_red      : port->mac;
    char*          name_p  = redundant ? port->red_ifname   : port->ifname;
    tux_bpf_dev_t* bpf_p   = redundant ? &port->bpf_red     : &port->bpf;

    if (ec_read_mac(ifname, mac_p) != 0) {
        return ERROR_IO;
    }

    if (tux_net_backend_probe(ifname, &port->avail) != 0) {
        memset(&port->avail, 0, sizeof(port->avail));
    }

    if (tux_bpf_open(bpf_p, ifname, (uint16_t)EC_ETHERTYPE) != 0) {
        return ERROR_IO;
    }

    unsigned ifindex = if_nametoindex(ifname);
    if (ifindex == 0u) {
        tux_bpf_close(bpf_p);
        return ERROR_IO;
    }
    *fd_p    = -1;
    *ifidx_p = (int)ifindex;
    strncpy(name_p, ifname, IF_NAMESIZE - 1);
    if (!redundant) {
        port->backend = TUX_NET_BACKEND_BPF;
    }
    return SUCCESS;
}
#endif /* TUX_PLATFORM_APPLE */

status_t ec_socket_open(ec_port_t* port, const char* ifname) {
    if (port == NULL || ifname == NULL || ifname[0] == '\0') {
        return ERROR_INVALID;
    }

    memset(port, 0, sizeof(*port));
    port->fd     = -1;
    port->fd_red = -1;
    port->backend = TUX_NET_BACKEND_NONE;
#if TUX_PLATFORM_APPLE
    /* Descriptores BPF en estado "no abierto" (0 sería stdin). */
    port->bpf.fd     = -1;
    port->bpf_red.fd = -1;
#endif

    return ec_open_link(port, ifname, false);
}

status_t ec_socket_open_redundant(ec_port_t* port, const char* ifname,
                                  const char* redundant_ifname) {
    if (port == NULL || ifname == NULL || redundant_ifname == NULL ||
        ifname[0] == '\0' || redundant_ifname[0] == '\0') {
        return ERROR_INVALID;
    }

    status_t st = ec_socket_open(port, ifname);
    if (st != SUCCESS) {
        return st;
    }

    if (ec_open_link(port, redundant_ifname, true) != SUCCESS) {
        ec_socket_close(port);
        return ERROR_IO;
    }
    port->redundant = true;
    return SUCCESS;
}

void ec_socket_close(ec_port_t* port) {
    if (port == NULL) {
        return;
    }
#if TUX_PLATFORM_LINUX
    tux_dpdk_close(&port->dpdk);
    tux_dpdk_close(&port->dpdk_red);
#endif
#if TUX_PLATFORM_APPLE
    tux_bpf_close(&port->bpf);
    tux_bpf_close(&port->bpf_red);
    port->bpf.fd     = -1;
    port->bpf_red.fd = -1;
#endif
    if (port->fd >= 0) {
        close(port->fd);
    }
    if (port->fd_red >= 0) {
        close(port->fd_red);
    }
    port->fd = -1;
    port->fd_red = -1;
    port->backend = TUX_NET_BACKEND_NONE;
    port->redundant = false;
}

/* ------------------------------------------------------------------ */
/* Envío / recepción                                                   */
/* ------------------------------------------------------------------ */

int ec_socket_send(ec_port_t* port, const uint8_t* frame, uint32_t len) {
    if (port == NULL || frame == NULL || len == 0u) {
        return -1;
    }

    if (port->backend == TUX_NET_BACKEND_DPDK_UIO) {
#if TUX_PLATFORM_LINUX
        int n = tux_dpdk_send(&port->dpdk, frame, len);
        if (n < 0) {
            port->frames_lost++;
            return -1;
        }
        if (port->redundant && port->dpdk_red.active) {
            (void)tux_dpdk_send(&port->dpdk_red, frame, len);
        }
        port->frames_tx++;
        return (int)len;
#else
        return -1;
#endif
    }

    if (port->backend == TUX_NET_BACKEND_BPF) {
#if TUX_PLATFORM_APPLE
        int n = tux_bpf_send(&port->bpf, frame, len);
        if (n < 0) {
            port->frames_lost++;
            return -1;
        }
        if (port->redundant && port->bpf_red.active) {
            (void)tux_bpf_send(&port->bpf_red, frame, len);
        }
        port->frames_tx++;
        return (int)len;
#else
        return -1;
#endif
    }

    /* AF_PACKET (u otro camino con descriptor). */
    if (port->fd < 0) {
        return -1;
    }
    ssize_t n = send(port->fd, frame, len, 0);
    if (n != (ssize_t)len) {
        port->frames_lost++;
        return -1;
    }
    port->frames_tx++;

    /* Redundancia: la MISMA trama por la NIC secundaria. */
    if (port->redundant && port->fd_red >= 0) {
        (void)send(port->fd_red, frame, len, 0);
    }
    return (int)len;
}

int ec_socket_recv(ec_port_t* port, uint8_t* frame, uint32_t bufsize, uint32_t timeout_us) {
    if (port == NULL || frame == NULL || bufsize == 0u) {
        return -1;
    }

    /* Camino DPDK: ráfaga de sondeo con plazo acotado. */
    if (port->backend == TUX_NET_BACKEND_DPDK_UIO) {
#if TUX_PLATFORM_LINUX
        int n = tux_dpdk_recv(&port->dpdk, frame, bufsize, timeout_us);
        if (n >= (int)(EC_ETH_HDR_LEN + EC_ECAT_HDR_LEN)) {
            uint16_t eth_type = (uint16_t)((frame[12] << 8) | frame[13]);
            if (eth_type == EC_ETHERTYPE) {
                port->frames_rx++;
                return n;
            }
        } else if (n < 0) {
            port->frames_lost++;
        }
        return -1;
#else
        return -1;
#endif
    }

    /* Camino BPF (macOS). El filtro de kernel ya restringe por EtherType. */
    if (port->backend == TUX_NET_BACKEND_BPF) {
#if TUX_PLATFORM_APPLE
        int n = tux_bpf_recv(&port->bpf, frame, bufsize, timeout_us);
        if (n >= (int)(EC_ETH_HDR_LEN + EC_ECAT_HDR_LEN)) {
            uint16_t eth_type = (uint16_t)((frame[12] << 8) | frame[13]);
            if (eth_type == EC_ETHERTYPE) {
                port->frames_rx++;
                return n;
            }
        } else if (n < 0) {
            port->frames_lost++;
        }
        return -1;
#else
        return -1;
#endif
    }

    /* Camino AF_PACKET (Linux): poll() acotado sobre reloj monotónico. */
    if (port->fd < 0) {
        return -1;
    }

    uint64_t deadline = ec_now_us() + (uint64_t)timeout_us;

    for (;;) {
        struct pollfd pfd[2];
        nfds_t nfds = 0u;
        pfd[nfds].fd = port->fd;
        pfd[nfds].events = POLLIN;
        pfd[nfds].revents = 0;
        nfds++;
        if (port->redundant && port->fd_red >= 0) {
            pfd[nfds].fd = port->fd_red;
            pfd[nfds].events = POLLIN;
            pfd[nfds].revents = 0;
            nfds++;
        }

        uint64_t now = ec_now_us();
        if (now >= deadline) {
            port->frames_lost++;
            return -1;
        }
        int wait_ms = (int)((deadline - now + 999u) / 1000u);
        if (wait_ms <= 0) {
            wait_ms = 1;
        }

        int pr = poll(pfd, nfds, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (pr == 0) {
            continue;   /* expirado el quantum: reevalúa el deadline */
        }

        for (nfds_t i = 0; i < nfds; i++) {
            if ((pfd[i].revents & POLLIN) == 0) {
                continue;
            }
            ssize_t n = recv(pfd[i].fd, frame, bufsize, 0);
            if (n < (ssize_t)(EC_ETH_HDR_LEN + EC_ECAT_HDR_LEN)) {
                continue;   /* trama corta o ajena: descártala */
            }
            uint16_t eth_type = (uint16_t)((frame[12] << 8) | frame[13]);
            if (eth_type != EC_ETHERTYPE) {
                continue;   /* no es EtherCAT */
            }
            port->frames_rx++;
            return (int)n;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Enumeración de interfaces (API pública)                             */
/* ------------------------------------------------------------------ */

static ec_interface_t s_ifaces[EC_MAX_INTERFACES];
static uint32_t s_iface_count = 0u;
static bool     s_iface_enumerated = false;

/* Familia de dirección del enlace en getifaddrs() según la plataforma. */
#if TUX_PLATFORM_LINUX
#define EC_LINK_AF AF_PACKET
#else
#define EC_LINK_AF AF_LINK
#endif

static void ec_enumerate_interfaces(void) {
    if (s_iface_enumerated) {
        return;
    }
    s_iface_enumerated = true;
    s_iface_count = 0u;

    struct ifaddrs* list = NULL;
    if (getifaddrs(&list) != 0 || list == NULL) {
        return;
    }

    for (struct ifaddrs* it = list; it && s_iface_count < EC_MAX_INTERFACES; it = it->ifa_next) {
        if (it->ifa_addr == NULL || it->ifa_addr->sa_family != EC_LINK_AF) {
            continue;
        }
        const char* name = it->ifa_name;

        bool seen = false;
        for (uint32_t i = 0; i < s_iface_count; i++) {
            if (strncmp(s_ifaces[i].name, name, sizeof(s_ifaces[i].name)) == 0) {
                seen = true;
                break;
            }
        }
        if (seen) {
            continue;
        }

        ec_interface_t* e = &s_ifaces[s_iface_count];
        memset(e, 0, sizeof(*e));
        strncpy(e->name, name, sizeof(e->name) - 1);
        e->ifindex = (int)if_nametoindex(name);
        e->is_up = ec_interface_is_up(name);
        (void)ec_read_mac(name, e->mac);
        s_iface_count++;
    }

    freeifaddrs(list);
}

uint32_t ec_interface_count(void) {
    ec_enumerate_interfaces();
    return s_iface_count;
}

const ec_interface_t* ec_interface(uint32_t index) {
    ec_enumerate_interfaces();
    if (index >= s_iface_count) {
        return NULL;
    }
    return &s_ifaces[index];
}

int ec_interface_index(const char* name) {
    if (name == NULL) {
        return -1;
    }
    ec_enumerate_interfaces();
    for (uint32_t i = 0; i < s_iface_count; i++) {
        if (strcmp(s_ifaces[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}
