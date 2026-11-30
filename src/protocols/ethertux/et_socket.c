/*
 * et_socket.c — Transporte de tiempo real de EtherTux (acceso óptimo al kernel).
 *
 * EtherTux opera sobre Ethernet comercial estándar. El mecanismo de acceso al
 * kernel se ELIGE de forma óptima y con DEGRADACIÓN ordenada mediante la capa
 * unificada `net_backend.h` (idéntico contrato que el maestro EtherCAT):
 *
 *   Linux
 *     1. DPDK / UIO   poll-mode puro sin kernel (si está instalado y la NIC
 *                     está ligada a vfio-pci/uio_pci_generic con hugepages).
 *                     Se resuelve con dlopen: no añade dependencia de build.
 *     2. AF_XDP       zero-copy por anillo compartido. Es un camino OPT-IN:
 *                     exige un programa XDP/eBPF de redirección que la librería
 *                     no carga (paso de despliegue del operador). Cuando el
 *                     llamador lo activa (`et_socket_xdp_enable`) el datapath lo
 *                     usa por delante de cualquier otro: es el más eficiente en
 *                     ejecución.
 *     3. AF_PACKET    socket crudo universal (CAP_NET_RAW), con
 *                     `PACKET_QDISC_BYPASS`, prioridad de socket, modo promiscuo
 *                     + difusión, `SO_TXTIME` (pacing por hardware) y anillo TX.
 *                     Es el SUELO de la degradación en Linux.
 *   Apple / macOS
 *     4. BPF          /dev/bpf*: única vía nativa en C para tramas Ethernet
 *                     crudas (no existen AF_PACKET ni DPDK/UIO en XNU).
 *
 * La sonda y la selección se ejecutan en la APERTURA del puerto (inicialización),
 * nunca en el camino caliente. Si el método preferido no se puede abrir, se
 * DESCIENDE al siguiente más eficiente disponible; nunca asciende. No hay
 * asignaciones dinámicas: el maestro aporta todos los búferes.
 *
 * IMPACTO EN WCET
 *   - DPDK: `rte_eth_tx_burst`/`rte_eth_rx_burst` sobre mbufs preasignados.
 *   - AF_XDP: descriptores en anillo mmap (sin syscall por trama).
 *   - AF_PACKET: un `send()`/`recvmsg()` con `poll()` acotado, o una ranura del
 *     anillo TX con una única llamada al sistema por lote.
 *   - BPF: un `write()` y `poll()`+`read()`+una copia acotada por trama.
 */
#include "et_internal.h"
#include "simd.h"   /* simd_memcpy: copia del datapath con dispatch runtime */

#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <net/if.h>
#include <netinet/in.h>
#include <ifaddrs.h>
#if TUX_PLATFORM_LINUX
#include <linux/if_packet.h>
#include <linux/if_ether.h>
#include <linux/net_tstamp.h>
#include <linux/if_xdp.h>
#include <linux/bpf.h>
#include <linux/filter.h>
#endif
#if TUX_PLATFORM_APPLE
#include <net/if_dl.h>
#endif

#if defined(__x86_64__)
    #include <immintrin.h>
#endif

/* Declaraciones internas del anillo TX (definidas al final del módulo, Linux). */
#if TUX_PLATFORM_LINUX
static uint8_t* et_ring_claim(et_port_t* port);
static void     et_ring_commit(et_port_t* port, uint8_t* slot, uint32_t len);
#endif

/* ------------------------------------------------------------------ */
/* Reloj monotónico (común a todas las plataformas)                    */
/* ------------------------------------------------------------------ */

static uint64_t et_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)(ts.tv_nsec / 1000);
}

/* ------------------------------------------------------------------ */
/* Lectura de la MAC de la interfaz (sin abrir el datapath)            */
/* ------------------------------------------------------------------ */

/*
 * Obtiene la dirección MAC de `ifname`. En Linux consulta SIOCGIFHWADDR; en
 * Darwin recorre getifaddrs() buscando el enlace AF_LINK. Devuelve 0 en éxito.
 */
static int et_read_mac(const char* ifname, uint8_t mac[6]) {
#if TUX_PLATFORM_LINUX
    if (ifname == NULL || strlen(ifname) >= IFNAMSIZ) {
        return -1;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -1;
    }
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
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

/* ------------------------------------------------------------------ */
/* Backends que ESTA capa de socket sabe explotar, por plataforma      */
/* ------------------------------------------------------------------ */

/*
 * AF_XDP se excluye de la elección automática en la apertura: necesita un
 * programa XDP de redirección que la librería no carga, de modo que activarlo
 * sin ese programa produciría un socket que no recibe nada. Permanece
 * disponible como optimización OPT-IN (`et_socket_xdp_enable`), y el datapath
 * lo usa por delante de los demás cuando está activo.
 */
static uint32_t et_supported_mask(void) {
#if TUX_PLATFORM_LINUX
    return (uint32_t)(TUX_NET_BIT(TUX_NET_BACKEND_DPDK_UIO) |
                      TUX_NET_BIT(TUX_NET_BACKEND_AF_PACKET));
#elif TUX_PLATFORM_APPLE
    return (uint32_t)TUX_NET_BIT(TUX_NET_BACKEND_BPF);
#else
    return 0u;
#endif
}

/* ------------------------------------------------------------------ */
/* Apertura del datapath AF_PACKET (Linux)                             */
/* ------------------------------------------------------------------ */

#if TUX_PLATFORM_LINUX
/*
 * Abre el socket crudo AF_PACKET con EtherType EtherTux y todos los ajustes de
 * baja latencia/ determinismo. `port->ifindex`/`port->ifname` deben estar ya
 * rellenos. Devuelve SUCCESS y deja `port->fd` listo, o ERROR_IO.
 */
static status_t et_open_af_packet(et_port_t* port, const char* ifname) {
    (void)ifname;
    int fd = socket(AF_PACKET, SOCK_RAW, htons((uint16_t)ET_ETHERTYPE));
    if (fd < 0) {
        /* Sin privilegios (CAP_NET_RAW) o familia no disponible. */
        return ERROR_IO;
    }

    struct sockaddr_ll addr;
    memset(&addr, 0, sizeof(addr));
    addr.sll_family = AF_PACKET;
    addr.sll_protocol = htons((uint16_t)ET_ETHERTYPE);
    addr.sll_ifindex = port->ifindex;
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(fd);
        return ERROR_IO;
    }

    /* Modo promiscuo: acepta tramas de cualquier nodo del segmento. */
    struct packet_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.mr_ifindex = port->ifindex;
    mreq.mr_type = PACKET_MR_PROMISC;
    (void)setsockopt(fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

    /* Suscripción a difusión (tramas dirigidas a FF:FF:…). */
    memset(&mreq, 0, sizeof(mreq));
    mreq.mr_ifindex = port->ifindex;
    mreq.mr_type = PACKET_MR_MULTICAST;
    mreq.mr_alen = 6;
    memset(mreq.mr_address, 0xFF, 6);
    (void)setsockopt(fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

    /* Eludir la disciplina de colas del kernel: menos latencia y jitter. */
    int bypass = 1;
    (void)setsockopt(fd, SOL_PACKET, PACKET_QDISC_BYPASS, &bypass, sizeof(bypass));

    /* Prioridad alta (selección de cola de hardware). */
    int prio = 6;
    (void)setsockopt(fd, SOL_SOCKET, SO_PRIORITY, &prio, sizeof(prio));

    /* Timestamps de recepción (hardware y software). */
#if defined(PACKET_TIMESTAMP)
    int timestamping = SOF_TIMESTAMPING_RX_HARDWARE | SOF_TIMESTAMPING_SOFTWARE |
                       SOF_TIMESTAMPING_RAW_HARDWARE;
    (void)setsockopt(fd, SOL_PACKET, PACKET_TIMESTAMP, &timestamping, sizeof(timestamping));
#endif

    /* Sondeo ocupado acotado en el propio driver (si kernel/NIC lo soportan). */
#ifdef SO_BUSY_POLL
    int busy_us = 25;
    (void)setsockopt(fd, SOL_SOCKET, SO_BUSY_POLL, &busy_us, sizeof(busy_us));
#endif
#ifdef SO_PREFER_BUSY_POLL
    int prefer = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_PREFER_BUSY_POLL, &prefer, sizeof(prefer));
#endif

    /* Pacing por hardware (Launch Time / ETF): se degrada si no está. */
#if defined(SO_TXTIME) && defined(SCM_TXTIME)
    struct sock_txtime txtime;
    memset(&txtime, 0, sizeof(txtime));
    txtime.clockid = CLOCK_MONOTONIC;
    txtime.flags = 0;
    if (setsockopt(fd, SOL_SOCKET, SO_TXTIME, &txtime, sizeof(txtime)) == 0) {
        port->txtime_enabled = true;
    }
#endif

    int rcvbuf = 1 << 20;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

    port->fd = fd;
    return SUCCESS;
}
#endif /* TUX_PLATFORM_LINUX */

/* ------------------------------------------------------------------ */
/* Apertura con selección óptima y degradación ordenada                */
/* ------------------------------------------------------------------ */

status_t et_socket_open(et_port_t* port, const char* ifname) {
    if (port == NULL || ifname == NULL || ifname[0] == '\0') {
        return ERROR_INVALID;
    }

    memset(port, 0, sizeof(*port));
    port->fd = -1;
    port->backend = TUX_NET_BACKEND_NONE;
#if TUX_PLATFORM_APPLE
    port->bpf.fd = -1;   /* 0 sería stdin: marca "no abierto" */
#endif

    unsigned ifindex = if_nametoindex(ifname);
    if (ifindex == 0u) {
        return ERROR_IO;
    }
    port->ifindex = (int)ifindex;
    strncpy(port->ifname, ifname, sizeof(port->ifname) - 1);
    port->ifname[sizeof(port->ifname) - 1] = '\0';

    if (et_read_mac(ifname, port->mac) != 0) {
        return ERROR_IO;
    }

    /* Sonda del conjunto de backends utilizables (fase de inicialización). */
    if (tux_net_backend_probe(ifname, &port->avail) != 0) {
        memset(&port->avail, 0, sizeof(port->avail));
    }

    /* Selección del más eficiente y apertura con degradación si falla. */
    uint32_t remaining = et_supported_mask();
    for (tux_net_backend_t b = tux_net_backend_select(&port->avail, remaining);
         b != TUX_NET_BACKEND_NONE;
         b = tux_net_backend_select(&port->avail, remaining)) {

        if (b == TUX_NET_BACKEND_DPDK_UIO) {
#if TUX_PLATFORM_LINUX
            if (tux_dpdk_open(&port->dpdk, ifname, port->mac, 0u) == 0) {
                port->backend = b;
                return SUCCESS;
            }
#endif
        } else if (b == TUX_NET_BACKEND_AF_PACKET) {
#if TUX_PLATFORM_LINUX
            if (et_open_af_packet(port, ifname) == SUCCESS) {
                port->backend = b;
                return SUCCESS;
            }
#endif
        } else if (b == TUX_NET_BACKEND_BPF) {
#if TUX_PLATFORM_APPLE
            if (tux_bpf_open(&port->bpf, ifname, (uint16_t)ET_ETHERTYPE) == 0) {
                port->backend = b;
                return SUCCESS;
            }
#endif
        }
        remaining &= ~TUX_NET_BIT(b);   /* descarta el backend fallido */
    }
    return ERROR_IO;
}

void et_socket_close(et_port_t* port) {
    if (port == NULL) {
        return;
    }
    et_socket_tx_ring_disable(port);
    et_socket_xdp_disable(port);
#if TUX_PLATFORM_LINUX
    tux_dpdk_close(&port->dpdk);
#endif
#if TUX_PLATFORM_APPLE
    tux_bpf_close(&port->bpf);
    port->bpf.fd = -1;
#endif
    if (port->fd >= 0) {
        close(port->fd);
    }
    port->fd = -1;
    port->txtime_enabled = false;
    port->backend = TUX_NET_BACKEND_NONE;
}

bool et_socket_txtime_enabled(const et_port_t* port) {
    return (port != NULL) && port->txtime_enabled;
}

/* ------------------------------------------------------------------ */
/* Envío                                                               */
/* ------------------------------------------------------------------ */

int et_socket_send(et_port_t* port, const uint8_t* frame, uint32_t len) {
    if (port == NULL || frame == NULL || len == 0u) {
        return -1;
    }

    /* AF_XDP: camino más eficiente en ejecución cuando está activo (opt-in). */
#if TUX_PLATFORM_LINUX
    if (port->xdp.xdp_active) {
        return et_socket_xdp_send(port, frame, len);
    }
#endif

    /* DPDK/UIO: poll-mode sin kernel. */
    if (port->backend == TUX_NET_BACKEND_DPDK_UIO) {
#if TUX_PLATFORM_LINUX
        if (tux_dpdk_send(&port->dpdk, frame, len) < 0) {
            return -1;
        }
        port->frames_tx++;
        port->bytes_tx += len;
        return (int)len;
#else
        return -1;
#endif
    }

    /* BPF: único camino nativo en macOS. */
    if (port->backend == TUX_NET_BACKEND_BPF) {
#if TUX_PLATFORM_APPLE
        if (tux_bpf_send(&port->bpf, frame, len) < 0) {
            return -1;
        }
        port->frames_tx++;
        port->bytes_tx += len;
        return (int)len;
#else
        return -1;
#endif
    }

    /* AF_PACKET: descriptor crudo (con anillo TX si está activo). */
    if (port->fd < 0) {
        return -1;
    }
    if (port->tx_ring_active) {
        if (et_socket_tx_ring_put(port, frame, len) != 0) {
            return -1;
        }
        (void)et_socket_tx_ring_kick(port);
        return (int)len;
    }
    ssize_t n = send(port->fd, frame, len, 0);
    if (n != (ssize_t)len) {
        return -1;
    }
    port->frames_tx++;
    port->bytes_tx += len;
    return (int)len;
}

/*
 * Envío por iovecs sin copiar la carga útil (Linux, AF_PACKET). Para DPDK/UIO,
 * BPF o AF_XDP se aplana en una trama contigua y se despacha por `et_socket_send`.
 */
int et_socket_send_iov(et_port_t* port, const void* hdr, uint32_t hdr_len,
                       const void* payload, uint32_t payload_len) {
    if (port == NULL || hdr == NULL || hdr_len == 0u) {
        return -1;
    }
    if (payload == NULL && payload_len > 0u) {
        return -1;
    }

    uint32_t total = hdr_len + payload_len;

#if TUX_PLATFORM_LINUX
    if (port->backend == TUX_NET_BACKEND_AF_PACKET && !port->xdp.xdp_active) {
        if (port->fd < 0) {
            return -1;
        }
        if (port->tx_ring_active) {
            if ((size_t)total + (size_t)TPACKET_HDRLEN > port->tx_frame_size) {
                return -1;
            }
            uint8_t* slot = et_ring_claim(port);
            if (slot == NULL) {
                (void)et_socket_tx_ring_kick(port);
                slot = et_ring_claim(port);
                if (slot == NULL) {
                    return -1;
                }
            }
            simd_memcpy(slot + TPACKET_HDRLEN, hdr, (size_t)hdr_len);
            if (payload_len > 0u) {
                simd_memcpy(slot + TPACKET_HDRLEN + hdr_len, payload, (size_t)payload_len);
            }
            et_ring_commit(port, slot, total);
            (void)et_socket_tx_ring_kick(port);
            return (int)total;
        }

        struct iovec iov[2];
        iov[0].iov_base = (void*)hdr;
        iov[0].iov_len = hdr_len;
        iov[1].iov_base = (void*)payload;
        iov[1].iov_len = payload_len;

        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = iov;
        msg.msg_iovlen = (payload_len > 0u) ? 2u : 1u;

        ssize_t n = sendmsg(port->fd, &msg, 0);
        if (n != (ssize_t)total) {
            return -1;
        }
        port->frames_tx++;
        port->bytes_tx += total;
        return (int)total;
    }
#endif

    if (total > ET_MAX_FRAME) {
        return -1;
    }
    uint8_t frame[ET_MAX_FRAME];
    simd_memcpy(frame, hdr, (size_t)hdr_len);
    if (payload_len > 0u) {
        simd_memcpy(frame + hdr_len, payload, (size_t)payload_len);
    }
    return et_socket_send(port, frame, total);
}

/*
 * Envío por lotes. En Linux con AF_PACKET y anillo activo se escriben todas las
 * tramas en sus ranuras y se hace UNA llamada al sistema para vaciarlas; sin
 * anillo se usa `sendmmsg`. En cualquier otro backend se aplana cada mensaje.
 */
int et_socket_send_batch(et_port_t* port, struct mmsghdr* msgs, uint32_t count) {
    if (port == NULL || msgs == NULL || count == 0u) {
        return -1;
    }

#if TUX_PLATFORM_LINUX
    if (port->backend == TUX_NET_BACKEND_AF_PACKET && !port->xdp.xdp_active && port->fd >= 0) {
        if (port->tx_ring_active) {
            uint32_t done = 0u;
            for (uint32_t i = 0; i < count; i++) {
                const struct msghdr* m = &msgs[i].msg_hdr;
                uint32_t total = 0u;
                for (size_t v = 0; v < (size_t)m->msg_iovlen; v++) {
                    total += (uint32_t)m->msg_iov[v].iov_len;
                }
                if (total == 0u || (size_t)total + (size_t)TPACKET_HDRLEN > port->tx_frame_size) {
                    break;
                }
                uint8_t* slot = et_ring_claim(port);
                if (slot == NULL) {
                    (void)et_socket_tx_ring_kick(port);   /* libera ranuras en vuelo */
                    slot = et_ring_claim(port);
                    if (slot == NULL) {
                        break;
                    }
                }
                uint32_t off = 0u;
                for (size_t v = 0; v < (size_t)m->msg_iovlen; v++) {
                    uint32_t n = (uint32_t)m->msg_iov[v].iov_len;
                    simd_memcpy(slot + TPACKET_HDRLEN + off, m->msg_iov[v].iov_base, (size_t)n);
                    off += n;
                }
                et_ring_commit(port, slot, total);
                done++;
            }
            if (done > 0u) {
                (void)et_socket_tx_ring_kick(port);
            }
            return (done > 0u) ? (int)done : -1;
        }

        int sent = sendmmsg(port->fd, msgs, count, 0);
        if (sent < 0) {
            return -1;
        }
        uint64_t bytes = 0;
        for (int i = 0; i < sent; i++) {
            const struct msghdr* m = &msgs[i].msg_hdr;
            for (size_t v = 0; v < (size_t)m->msg_iovlen; v++) {
                bytes += m->msg_iov[v].iov_len;
            }
        }
        port->frames_tx += (uint64_t)sent;
        port->bytes_tx += bytes;
        return sent;
    }
#endif

    /* Fallback común (DPDK/UIO, BPF, AF_XDP): aplana cada mensaje. */
    uint32_t done = 0u;
    for (uint32_t i = 0; i < count; i++) {
        const struct msghdr* m = &msgs[i].msg_hdr;
        uint32_t total = 0u;
        for (size_t v = 0; v < (size_t)m->msg_iovlen; v++) {
            total += (uint32_t)m->msg_iov[v].iov_len;
        }
        if (total == 0u || total > ET_MAX_FRAME) {
            break;
        }
        uint8_t frame[ET_MAX_FRAME];
        uint32_t off = 0u;
        for (size_t v = 0; v < (size_t)m->msg_iovlen; v++) {
            uint32_t n = (uint32_t)m->msg_iov[v].iov_len;
            simd_memcpy(frame + off, m->msg_iov[v].iov_base, (size_t)n);
            off += n;
        }
        if (et_socket_send(port, frame, total) < 0) {
            break;
        }
        done++;
    }
    return (done > 0u) ? (int)done : -1;
}

/*
 * Envío con instante de transmisión (pacing). El `SO_TXTIME` solo existe en el
 * socket AF_PACKET de Linux; en el resto de backends se degrada a envío
 * inmediato sin fallar (mismo contrato de retorno).
 */
int et_socket_send_at(et_port_t* port, const uint8_t* frame, uint32_t len,
                      uint64_t deadline_ns) {
    if (port == NULL || frame == NULL || len == 0u) {
        return -1;
    }

#if TUX_PLATFORM_LINUX && defined(SO_TXTIME) && defined(SCM_TXTIME)
    if (port->backend == TUX_NET_BACKEND_AF_PACKET && !port->xdp.xdp_active &&
        port->txtime_enabled && port->fd >= 0) {
        struct iovec iov;
        iov.iov_base = (void*)frame;
        iov.iov_len = len;

        char cbuf[CMSG_SPACE(sizeof(uint64_t))];
        memset(cbuf, 0, sizeof(cbuf));

        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof(cbuf);

        struct cmsghdr* cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_TXTIME;
        cm->cmsg_len = CMSG_LEN(sizeof(uint64_t));
        memcpy(CMSG_DATA(cm), &deadline_ns, sizeof(deadline_ns));

        ssize_t n = sendmsg(port->fd, &msg, 0);
        if (n == (ssize_t)len) {
            port->frames_tx++;
            port->bytes_tx += len;
            return (int)len;
        }
        if (errno == EINVAL || errno == ENOTSUP || errno == EOPNOTSUPP) {
            /* El qdisc/la NIC no aplican el instante: degrada a envío inmediato. */
            port->txtime_enabled = false;
        } else {
            return -1;
        }
    }
#else
    (void)deadline_ns;
#endif

    return et_socket_send(port, frame, len);
}

/* ------------------------------------------------------------------ */
/* Velocidad del enlace                                                */
/* ------------------------------------------------------------------ */

uint64_t et_socket_link_bps(const char* ifname) {
#if TUX_PLATFORM_LINUX
    if (ifname == NULL || ifname[0] == '\0') {
        return 0u;
    }
    char path[128];
    int n = snprintf(path, sizeof(path), "/sys/class/net/%s/speed", ifname);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return 0u;
    }
    FILE* f = fopen(path, "r");
    if (f == NULL) {
        return 0u;
    }
    long mbps = -1;
    if (fscanf(f, "%ld", &mbps) != 1) {
        mbps = -1;
    }
    (void)fclose(f);
    if (mbps <= 0) {
        return 0u;   /* interfaz caída o sin enlace */
    }
    return (uint64_t)mbps * 1000000ull;
#else
    (void)ifname;   /* sin sysfs en Darwin: el maestro usa el valor explícito */
    return 0u;
#endif
}

/* ==================================================================== */
/* Recepción                                                            */
/* ==================================================================== */

int et_socket_recv(et_port_t* port, uint8_t* frame, uint32_t bufsize,
                   uint32_t timeout_us, uint64_t* out_rx_timestamp) {
    if (port == NULL || frame == NULL || bufsize == 0u) {
        return -1;
    }
    if (out_rx_timestamp != NULL) {
        *out_rx_timestamp = 0;
    }

    /* AF_XDP: camino más eficiente en ejecución cuando está activo (opt-in). */
#if TUX_PLATFORM_LINUX
    if (port->xdp.xdp_active) {
        return et_socket_xdp_recv(port, frame, bufsize, timeout_us, out_rx_timestamp);
    }
#endif

    /* DPDK/UIO: ráfaga de sondeo con plazo acotado. */
    if (port->backend == TUX_NET_BACKEND_DPDK_UIO) {
#if TUX_PLATFORM_LINUX
        int n = tux_dpdk_recv(&port->dpdk, frame, bufsize, timeout_us);
        if (n >= (int)(ET_ETH_HDR_SIZE + ET_HEADER_SIZE)) {
            uint16_t eth_type = (uint16_t)((frame[12] << 8) | frame[13]);
            if (eth_type == ET_ETHERTYPE) {
                port->frames_rx++;
                port->bytes_rx += (uint32_t)n;
                return n;
            }
        }
        return -1;
#else
        return -1;
#endif
    }

    /* BPF (macOS): el filtro de kernel ya restringe por EtherType. */
    if (port->backend == TUX_NET_BACKEND_BPF) {
#if TUX_PLATFORM_APPLE
        int n = tux_bpf_recv(&port->bpf, frame, bufsize, timeout_us);
        if (n >= (int)(ET_ETH_HDR_SIZE + ET_HEADER_SIZE)) {
            uint16_t eth_type = (uint16_t)((frame[12] << 8) | frame[13]);
            if (eth_type == ET_ETHERTYPE) {
                port->frames_rx++;
                port->bytes_rx += (uint32_t)n;
                return n;
            }
        }
        return -1;
#else
        return -1;
#endif
    }

#if TUX_PLATFORM_LINUX
    /* AF_PACKET: sondeo acotado sobre reloj monotónico (con timestamps). */
    if (port->fd < 0) {
        return -1;
    }

    uint64_t deadline = et_now_us() + (uint64_t)timeout_us;

    for (;;) {
        struct iovec iov;
        iov.iov_base = frame;
        iov.iov_len = bufsize;

        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;

        char cbuf[CMSG_SPACE(sizeof(struct timeval)) + CMSG_SPACE(sizeof(int))];
        memset(cbuf, 0, sizeof(cbuf));
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof(cbuf);

        ssize_t n = recvmsg(port->fd, &msg, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                uint64_t now = et_now_us();
                if (now >= deadline) {
                    return -1;
                }
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return 0;
        }

        /* Extrae el timestamp de recepción si el kernel lo aportó. */
        if (out_rx_timestamp != NULL) {
            struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
            if (cmsg != NULL && cmsg->cmsg_level == SOL_SOCKET &&
                cmsg->cmsg_type == SO_TIMESTAMP) {
                struct timeval* ts = (struct timeval*)CMSG_DATA(cmsg);
                if (ts != NULL) {
                    *out_rx_timestamp = (uint64_t)ts->tv_sec * 1000000000ull +
                                        (uint64_t)ts->tv_usec * 1000ull;
                }
            }
        }

        /* Descarta tramas ajenas y valida longitud mínima de EtherTux. */
        uint16_t eth_type = (uint16_t)((frame[12] << 8) | frame[13]);
        if (eth_type == ET_ETHERTYPE) {
            if (n < (ssize_t)(ET_ETH_HDR_SIZE + ET_HEADER_SIZE)) {
                continue;   /* ajena o muy corta: sigue drenando */
            }
            port->frames_rx++;
            port->bytes_rx += (uint32_t)n;
            return (int)n;
        }
        continue;   /* ajena: sigue drenando */
    }
#else
    return -1;   /* AF_PACKET no existe en esta plataforma */
#endif
}

/* ========================================================================
 * Anillo de transmisión PACKET_TX_RING (Linux)
 * ========================================================================
 *
 * El kernel mapea un anillo de tramas en user space: la aplicación escribe la
 * trama en su ranura y marca `TP_STATUS_SEND_REQUEST`, y un único `send()`
 * vacía TODAS las ranuras marcadas. Con lotes de 16 tramas se pasa de 16
 * llamadas al sistema a una, que es el coste dominante al transmitir tramas
 * pequeñas (100–300 B).
 */
#if TUX_PLATFORM_LINUX

#define ET_TX_RING_FRAME_BYTES 2048u

bool et_socket_tx_ring_active(const et_port_t* port) {
    return (port != NULL) && port->tx_ring_active;
}

bool et_socket_tx_ring_enable(et_port_t* port, uint32_t frames) {
    if (port == NULL || port->fd < 0 || port->tx_ring_active) {
        return false;
    }
    if (frames < 8u) {
        frames = 8u;
    }
    if (frames > 2048u) {
        frames = 2048u;
    }
    /* Potencia de dos: `claim` indexa con máscara, sin división por ranura. */
    uint32_t pow2 = 8u;
    while (pow2 < frames) {
        pow2 <<= 1u;
    }
    frames = pow2;

    /* Dos tramas por bloque de 4 KiB (block_size debe ser múltiplo de página). */
    const uint32_t per_block  = 2u;
    const uint32_t block_size = ET_TX_RING_FRAME_BYTES * per_block;
    const uint32_t block_nr   = frames / per_block;

    struct tpacket_req req;
    memset(&req, 0, sizeof(req));
    req.tp_block_size = block_size;
    req.tp_block_nr   = block_nr;
    req.tp_frame_size = ET_TX_RING_FRAME_BYTES;
    req.tp_frame_nr   = block_nr * per_block;

    if (setsockopt(port->fd, SOL_PACKET, PACKET_TX_RING, &req, sizeof(req)) < 0) {
        return false;
    }

    void* ring = mmap(NULL, (size_t)block_size * (size_t)block_nr,
                      PROT_READ | PROT_WRITE, MAP_SHARED, port->fd, 0);
    if (ring == MAP_FAILED) {
        return false;
    }

    port->tx_ring        = (uint8_t*)ring;
    port->tx_ring_bytes  = (size_t)block_size * (size_t)block_nr;
    port->tx_frame_size  = ET_TX_RING_FRAME_BYTES;
    port->tx_frame_nr    = req.tp_frame_nr;
    port->tx_frame_mask  = req.tp_frame_nr - 1u;
    port->tx_head        = 0u;
    port->tx_reserved    = false;
    port->tx_ring_active = true;
    return true;
}

void et_socket_tx_ring_disable(et_port_t* port) {
    if (port == NULL || !port->tx_ring_active) {
        return;
    }
    if (port->tx_ring != NULL) {
        (void)munmap(port->tx_ring, port->tx_ring_bytes);
    }
    /* Libera también el anillo del kernel; sin esto el socket queda ligado al
     * anillo y no admite el camino normal de `sendmsg`. */
    struct tpacket_req zero;
    memset(&zero, 0, sizeof(zero));
    (void)setsockopt(port->fd, SOL_PACKET, PACKET_TX_RING, &zero, sizeof(zero));

    port->tx_ring        = NULL;
    port->tx_ring_bytes  = 0u;
    port->tx_frame_nr    = 0u;
    port->tx_ring_active = false;
}

/* Reserva la siguiente ranura libre del anillo (NULL si están todas en vuelo).
 * Prefetchea la siguiente ranura mientras se evalúa la actual (B-7). */
static uint8_t* et_ring_claim(et_port_t* port) {
    for (uint32_t n = 0; n < port->tx_frame_nr; n++) {
        const uint32_t idx = port->tx_head;
        const uint32_t next_idx = (idx + 1u) & port->tx_frame_mask;
        uint8_t* slot = port->tx_ring + (size_t)idx * port->tx_frame_size;
        struct tpacket_hdr* h = (struct tpacket_hdr*)(void*)slot;

        /* Prefetch de la siguiente ranura para reducir cache miss. */
#if defined(__x86_64__)
        _mm_prefetch((const char*)(port->tx_ring + (size_t)next_idx * port->tx_frame_size), _MM_HINT_T0);
#elif defined(__aarch64__)
        __builtin_prefetch(port->tx_ring + (size_t)next_idx * port->tx_frame_size, 1, 3);
#endif

        port->tx_head = next_idx;
        if (h->tp_status == TP_STATUS_AVAILABLE) {
            return slot;
        }
    }
    return NULL;
}

static void et_ring_commit(et_port_t* port, uint8_t* slot, uint32_t len) {
    struct tpacket_hdr* h = (struct tpacket_hdr*)(void*)slot;
    h->tp_len     = (unsigned int)len;
    h->tp_snaplen = (unsigned int)len;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    h->tp_status  = TP_STATUS_SEND_REQUEST;
    port->frames_tx++;
    port->bytes_tx += len;
}

uint8_t* et_socket_tx_reserve(et_port_t* port) {
    if (port == NULL || !port->tx_ring_active || port->tx_reserved) {
        return NULL;
    }
    uint8_t* slot = et_ring_claim(port);
    if (slot == NULL) {
        (void)et_socket_tx_ring_kick(port);
        slot = et_ring_claim(port);
        if (slot == NULL) {
            return NULL;
        }
    }
    port->tx_reserved = true;
    return slot + TPACKET_HDRLEN;
}

void et_socket_tx_commit(et_port_t* port, uint32_t len) {
    if (port == NULL || !port->tx_reserved) {
        return;
    }
    uint8_t* slot = port->tx_ring +
                    (size_t)((port->tx_head - 1u) & port->tx_frame_mask) * port->tx_frame_size;
    et_ring_commit(port, slot, len);
    port->tx_reserved = false;
}

/* Descarta una reserva sin enviarla: la ranura sigue AVAILABLE para reutilizarse. */
void et_socket_tx_cancel(et_port_t* port) {
    if (port != NULL) {
        port->tx_reserved = false;
    }
}

int et_socket_tx_ring_put(et_port_t* port, const uint8_t* frame, uint32_t len) {
    if (port == NULL || !port->tx_ring_active || frame == NULL || len == 0u) {
        return -1;
    }
    if ((size_t)len + (size_t)TPACKET_HDRLEN > port->tx_frame_size) {
        return -1;
    }

    /* Backpressure con spin-wait: si el anillo está lleno, kick y reintentar
     * con spin corto antes que fallar. Evita saltos bruscos de throughput. */
    for (uint32_t attempt = 0; attempt < 4u; attempt++) {
        uint8_t* slot = et_ring_claim(port);
        if (slot != NULL) {
            simd_memcpy(slot + TPACKET_HDRLEN, frame, (size_t)len);
            et_ring_commit(port, slot, len);
            return 0;
        }
        (void)et_socket_tx_ring_kick(port);
        for (volatile int spin = 0; spin < 64; spin++) {
#if defined(__x86_64__)
            __asm__ __volatile__("pause" : : : "memory");
#elif defined(__aarch64__)
            __asm__ __volatile__("yield" : : : "memory");
#endif
        }
    }
    return -1;
}

int et_socket_tx_ring_kick(et_port_t* port) {
    if (port == NULL || !port->tx_ring_active) {
        return -1;
    }
    ssize_t n = send(port->fd, NULL, 0, 0);
    return (n < 0) ? -1 : (int)n;
}

int et_socket_tx_ring_space(const et_port_t* port) {
    return (port != NULL && port->tx_ring_active) ? (int)port->tx_frame_nr : 0;
}

#else  /* !TUX_PLATFORM_LINUX — el anillo TX no existe fuera de Linux */

bool et_socket_tx_ring_active(const et_port_t* port) {
    (void)port;
    return false;
}

bool et_socket_tx_ring_enable(et_port_t* port, uint32_t frames) {
    (void)port;
    (void)frames;
    return false;
}

void et_socket_tx_ring_disable(et_port_t* port) {
    (void)port;
}

int et_socket_tx_ring_put(et_port_t* port, const uint8_t* frame, uint32_t len) {
    (void)port;
    (void)frame;
    (void)len;
    return -1;
}

int et_socket_tx_ring_kick(et_port_t* port) {
    (void)port;
    return -1;
}

int et_socket_tx_ring_space(const et_port_t* port) {
    (void)port;
    return 0;
}

uint8_t* et_socket_tx_reserve(et_port_t* port) {
    (void)port;
    return NULL;
}

void et_socket_tx_commit(et_port_t* port, uint32_t len) {
    (void)port;
    (void)len;
}

void et_socket_tx_cancel(et_port_t* port) {
    (void)port;
}

#endif /* TUX_PLATFORM_LINUX */

/* ========================================================================
 * AF_XDP zero-copy (Linux)
 * ========================================================================
 *
 * Cierra el círculo de la degradación: es el backend de acceso al kernel más
 * eficiente tras DPDK, pero requiere que el operador cargue un programa XDP de
 * redirección. Cuando `et_socket_xdp_enable` tiene éxito, `et_socket_send` y
 * `et_socket_recv` lo prefieren automáticamente sobre AF_PACKET.
 *
 * Arquitectura:
 *   - UMEM: área de memoria compartida (mmap) con frames de tamaño fijo
 *   - Fill Queue (FQ): user space → kernel (buffers libres para RX)
 *   - Completion Queue (CQ): kernel → user space (buffers completados TX)
 *   - TX Ring: user space → kernel (descriptores de trama a enviar)
 *   - RX Ring: kernel → user space (descriptores de trama recibida)
 */
#if TUX_PLATFORM_LINUX

bool et_socket_xdp_enable(et_port_t* port, uint32_t queue_id) {
    if (port == NULL || port->fd < 0 || port->xdp.xdp_active) {
        return false;
    }

    /* Crear socket AF_XDP */
    struct sockaddr_xdp sxdp = {0};
    sxdp.sxdp_family = AF_XDP;
    sxdp.sxdp_ifindex = port->ifindex;
    sxdp.sxdp_queue_id = queue_id;
    sxdp.sxdp_flags = XDP_COPY;  /* Empezar con copy mode; zero-copy requiere UMEM */

    int xsk_fd = socket(AF_XDP, SOCK_RAW, 0);
    if (xsk_fd < 0) {
        return false;
    }

    /* Configurar UMEM (memoria compartida para frames) */
    const uint32_t frame_size = ET_XDP_UMEM_FRAME_SIZE;
    const uint32_t frame_headroom = ET_XDP_UMEM_FRAME_HEADROOM;
    const uint32_t num_frames = ET_XDP_RING_SIZE;

    size_t umem_size = (size_t)num_frames * frame_size;
    void* umem_area = mmap(NULL, umem_size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (umem_area == MAP_FAILED) {
        close(xsk_fd);
        return false;
    }

    /* Registrar UMEM */
    struct xdp_umem_reg reg = {
        .addr = (__u64)(uintptr_t)umem_area,
        .len = umem_size,
        .chunk_size = frame_size,
        .headroom = frame_headroom,
    };
    if (setsockopt(xsk_fd, SOL_XDP, XDP_UMEM_REG, &reg, sizeof(reg)) < 0) {
        munmap(umem_area, umem_size);
        close(xsk_fd);
        return false;
    }

    /* Configurar anillos TX y RX */
    struct xdp_mmap_offsets off = {0};
    socklen_t optlen = sizeof(off);
    if (getsockopt(xsk_fd, SOL_XDP, XDP_MMAP_OFFSETS, &off, &optlen) < 0) {
        munmap(umem_area, umem_size);
        close(xsk_fd);
        return false;
    }

    /* Tamaños de anillos (potencia de 2) */
    const uint32_t ring_size = num_frames;
    const uint32_t mask = ring_size - 1;

    /* Mapear anillos */
    size_t tx_ring_size = off.tx.desc + ring_size * sizeof(struct xdp_desc);
    size_t rx_ring_size = off.rx.desc + ring_size * sizeof(struct xdp_desc);
    size_t fq_ring_size = off.fr.desc + ring_size * sizeof(__u64);
    size_t cq_ring_size = off.cr.desc + ring_size * sizeof(__u64);

    void* tx_ring_ptr = mmap(NULL, tx_ring_size, PROT_READ | PROT_WRITE,
                             MAP_SHARED | MAP_POPULATE, xsk_fd, XDP_PGOFF_TX_RING);
    void* rx_ring_ptr = mmap(NULL, rx_ring_size, PROT_READ | PROT_WRITE,
                             MAP_SHARED | MAP_POPULATE, xsk_fd, XDP_PGOFF_RX_RING);
    void* fq_ring_ptr = mmap(NULL, fq_ring_size, PROT_READ | PROT_WRITE,
                             MAP_SHARED | MAP_POPULATE, xsk_fd, XDP_UMEM_PGOFF_FILL_RING);
    void* cq_ring_ptr = mmap(NULL, cq_ring_size, PROT_READ | PROT_WRITE,
                             MAP_SHARED | MAP_POPULATE, xsk_fd, XDP_UMEM_PGOFF_COMPLETION_RING);

    if (tx_ring_ptr == MAP_FAILED || rx_ring_ptr == MAP_FAILED ||
        fq_ring_ptr == MAP_FAILED || cq_ring_ptr == MAP_FAILED) {
        if (tx_ring_ptr != MAP_FAILED) munmap(tx_ring_ptr, tx_ring_size);
        if (rx_ring_ptr != MAP_FAILED) munmap(rx_ring_ptr, rx_ring_size);
        if (fq_ring_ptr != MAP_FAILED) munmap(fq_ring_ptr, fq_ring_size);
        if (cq_ring_ptr != MAP_FAILED) munmap(cq_ring_ptr, cq_ring_size);
        munmap(umem_area, umem_size);
        close(xsk_fd);
        return false;
    }

    /* Bind socket */
    if (bind(xsk_fd, (struct sockaddr*)&sxdp, sizeof(sxdp)) < 0) {
        munmap(tx_ring_ptr, tx_ring_size);
        munmap(rx_ring_ptr, rx_ring_size);
        munmap(fq_ring_ptr, fq_ring_size);
        munmap(cq_ring_ptr, cq_ring_size);
        munmap(umem_area, umem_size);
        close(xsk_fd);
        return false;
    }

    /* Llenar Fill Queue inicial con todos los frames */
    __u64* fq = (__u64*)((char*)fq_ring_ptr + off.fr.desc);
    for (uint32_t i = 0; i < ring_size; i++) {
        fq[i & mask] = (__u64)i * frame_size;
    }
    volatile __u32* fq_producer = (volatile __u32*)((char*)fq_ring_ptr + off.fr.producer);
    *fq_producer = ring_size;

    /* Guardar estado */
    port->xdp.xsk_fd = xsk_fd;
    port->xdp.queue_id = queue_id;
    port->xdp.umem_area = umem_area;
    port->xdp.umem_size = umem_size;
    port->xdp.frame_size = frame_size;
    port->xdp.frame_headroom = frame_headroom;
    port->xdp.tx_ring = (struct xdp_ring*)tx_ring_ptr;
    port->xdp.rx_ring = (struct xdp_ring*)rx_ring_ptr;
    port->xdp.fq_ring = (struct xdp_ring*)fq_ring_ptr;
    port->xdp.cq_ring = (struct xdp_ring*)cq_ring_ptr;
    port->xdp.tx_producer = 0;
    port->xdp.rx_consumer = 0;
    port->xdp.fq_producer = ring_size;
    port->xdp.cq_consumer = 0;
    port->xdp.xdp_active = true;

    port->tx_mode = ET_TX_XDP;
    return true;
}

void et_socket_xdp_disable(et_port_t* port) {
    if (port == NULL || !port->xdp.xdp_active) {
        return;
    }

    if (port->xdp.tx_ring) {
        struct xdp_mmap_offsets off = {0};
        socklen_t optlen = sizeof(off);
        getsockopt(port->xdp.xsk_fd, SOL_XDP, XDP_MMAP_OFFSETS, &off, &optlen);
        size_t ring_size = ET_XDP_RING_SIZE;
        size_t tx_ring_size = off.tx.desc + ring_size * sizeof(struct xdp_desc);
        size_t rx_ring_size = off.rx.desc + ring_size * sizeof(struct xdp_desc);
        size_t fq_ring_size = off.fr.desc + ring_size * sizeof(__u64);
        size_t cq_ring_size = off.cr.desc + ring_size * sizeof(__u64);

        if (port->xdp.tx_ring) munmap(port->xdp.tx_ring, tx_ring_size);
        if (port->xdp.rx_ring) munmap(port->xdp.rx_ring, rx_ring_size);
        if (port->xdp.fq_ring) munmap(port->xdp.fq_ring, fq_ring_size);
        if (port->xdp.cq_ring) munmap(port->xdp.cq_ring, cq_ring_size);
    }

    if (port->xdp.umem_area) {
        munmap(port->xdp.umem_area, port->xdp.umem_size);
    }

    if (port->xdp.xsk_fd >= 0) {
        close(port->xdp.xsk_fd);
    }

    memset(&port->xdp, 0, sizeof(port->xdp));
    port->tx_mode = ET_TX_SYSCALL;
}

bool et_socket_xdp_active(const et_port_t* port) {
    return (port != NULL) && port->xdp.xdp_active;
}

/* Llenar Fill Queue con buffers disponibles */
int et_socket_xdp_fill_buffers(et_port_t* port) {
    if (!port->xdp.xdp_active) {
        return -1;
    }

    const uint32_t ring_size = ET_XDP_RING_SIZE;
    const uint32_t mask = ring_size - 1;
    const uint32_t frame_size = port->xdp.frame_size;

    __u64* fq = (__u64*)((char*)port->xdp.fq_ring + port->xdp.fq_ring->fr.desc);
    volatile __u32* fq_producer = (volatile __u32*)((char*)port->xdp.fq_ring + port->xdp.fq_ring->fr.producer);
    volatile __u32* fq_consumer = (volatile __u32*)((char*)port->xdp.fq_ring + port->xdp.fq_ring->fr.consumer);

    uint32_t produced = *fq_producer;
    uint32_t consumed = *fq_consumer;
    uint32_t free_slots = ring_size - (produced - consumed);

    int filled = 0;
    while (free_slots > 0) {
        fq[produced & mask] = (__u64)filled * frame_size;  /* offset en UMEM */
        produced++;
        free_slots--;
        filled++;
    }

    __atomic_thread_fence(__ATOMIC_RELEASE);
    *fq_producer = produced;
    return filled;
}

int et_socket_xdp_send(et_port_t* port, const uint8_t* frame, uint32_t len) {
    if (!port->xdp.xdp_active || frame == NULL || len == 0) {
        return -1;
    }
    if (len > port->xdp.frame_size - port->xdp.frame_headroom) {
        return -1;  /* trama demasiado grande */
    }

    const uint32_t ring_size = ET_XDP_RING_SIZE;
    const uint32_t mask = ring_size - 1;

    struct xdp_ring* tx = port->xdp.tx_ring;
    volatile __u32* tx_producer = (volatile __u32*)((char*)tx + tx->tx.producer);
    volatile __u32* tx_consumer = (volatile __u32*)((char*)tx + tx->tx.consumer);

    uint32_t prod = *tx_producer;
    uint32_t cons = *tx_consumer;

    /* Comprobar espacio disponible */
    if ((prod - cons) >= ring_size) {
        /* TX ring lleno: procesar completion queue para liberar */
        struct xdp_ring* cq = port->xdp.cq_ring;
        volatile __u32* cq_consumer = (volatile __u32*)((char*)cq + cq->cr.consumer);
        volatile __u32* cq_producer = (volatile __u32*)((char*)cq + cq->cr.producer);
        __u64* cq_desc = (__u64*)((char*)cq + cq->cr.desc);

        while (*cq_consumer != *cq_producer) {
            __u64 addr = cq_desc[*cq_consumer & mask];
            __u64* fq = (__u64*)((char*)port->xdp.fq_ring + port->xdp.fq_ring->fr.desc);
            volatile __u32* fq_producer = (volatile __u32*)((char*)port->xdp.fq_ring + port->xdp.fq_ring->fr.producer);
            fq[*fq_producer & mask] = addr;
            (*fq_producer)++;
            (*cq_consumer)++;
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        cons = *tx_consumer;
        if ((prod - cons) >= ring_size) {
            return -1;  /* sigue lleno */
        }
    }

    /* Copiar trama al buffer UMEM (con headroom) */
    uint64_t addr = (__u64)(prod & mask) * port->xdp.frame_size;
    uint8_t* dst = (uint8_t*)port->xdp.umem_area + addr + port->xdp.frame_headroom;
    simd_memcpy(dst, frame, (size_t)len);

    /* Encolar descriptor TX */
    struct xdp_desc* tx_desc = (struct xdp_desc*)((char*)tx + tx->tx.desc);
    tx_desc[prod & mask] = (struct xdp_desc){
        .addr = addr + port->xdp.frame_headroom,
        .len = len,
    };

    __atomic_thread_fence(__ATOMIC_RELEASE);
    *tx_producer = prod + 1;

    port->frames_tx++;
    port->bytes_tx += len;
    return (int)len;
}

int et_socket_xdp_send_batch(et_port_t* port, const uint8_t** frames, const uint32_t* lens, uint32_t count) {
    if (!port->xdp.xdp_active || frames == NULL || lens == NULL || count == 0) {
        return -1;
    }

    int sent = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (et_socket_xdp_send(port, frames[i], lens[i]) >= 0) {
            sent++;
        } else {
            break;
        }
    }
    return sent;
}

int et_socket_xdp_recv(et_port_t* port, uint8_t* frame, uint32_t bufsize,
                      uint32_t timeout_us, uint64_t* out_rx_timestamp) {
    if (!port->xdp.xdp_active || frame == NULL || bufsize == 0) {
        return -1;
    }

    const uint32_t ring_size = ET_XDP_RING_SIZE;
    const uint32_t mask = ring_size - 1;

    struct xdp_ring* rx = port->xdp.rx_ring;
    volatile __u32* rx_producer = (volatile __u32*)((char*)rx + rx->rx.producer);
    volatile __u32* rx_consumer = (volatile __u32*)((char*)rx + rx->rx.consumer);
    struct xdp_desc* rx_desc = (struct xdp_desc*)((char*)rx + rx->rx.desc);

    uint64_t deadline = et_now_us() + timeout_us;

    for (;;) {
        uint32_t prod = *rx_producer;
        uint32_t cons = *rx_consumer;

        if (cons != prod) {
            /* Hay trama disponible */
            struct xdp_desc desc = rx_desc[cons & mask];
            uint8_t* src = (uint8_t*)port->xdp.umem_area + desc.addr;
            uint32_t len = desc.len;

            if (len > bufsize) {
                len = bufsize;
            }
            simd_memcpy(frame, src, (size_t)len);

            /* Devolver buffer al Fill Queue */
            __u64* fq = (__u64*)((char*)port->xdp.fq_ring + port->xdp.fq_ring->fr.desc);
            volatile __u32* fq_producer = (volatile __u32*)((char*)port->xdp.fq_ring + port->xdp.fq_ring->fr.producer);
            fq[*fq_producer & mask] = desc.addr;
            (*fq_producer)++;

            __atomic_thread_fence(__ATOMIC_RELEASE);
            *rx_consumer = cons + 1;

            port->frames_rx++;
            port->bytes_rx += len;

            if (out_rx_timestamp) {
                *out_rx_timestamp = get_timestamp_ns();
            }
            return (int)len;
        }

        /* Timeout check */
        if (timeout_us > 0) {
            uint64_t now = et_now_us();
            if (now >= deadline) {
                return -1;
            }
        }

        /* Llenar FQ si está bajo */
        et_socket_xdp_fill_buffers(port);

        /* Poll breve */
        struct pollfd pfd = { .fd = port->xdp.xsk_fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 1);
        if (pr < 0 && errno != EINTR) {
            return -1;
        }
    }
}

void et_socket_xdp_set_mode(et_port_t* port, et_tx_mode_t mode) {
    if (port == NULL) {
        return;
    }
    port->tx_mode_requested = mode;

    /* Intentar cambiar de modo si es posible */
    if (mode == ET_TX_XDP && !port->xdp.xdp_active) {
        (void)et_socket_xdp_enable(port, 0);
    } else if (mode == ET_TX_RING && !port->tx_ring_active) {
        (void)et_socket_tx_ring_enable(port, 256);
    } else if (mode == ET_TX_SYSCALL) {
        if (port->xdp.xdp_active) {
            et_socket_xdp_disable(port);
        }
        if (port->tx_ring_active) {
            et_socket_tx_ring_disable(port);
        }
    }
}

#else  /* !TUX_PLATFORM_LINUX — AF_XDP no existe fuera de Linux */

bool et_socket_xdp_enable(et_port_t* port, uint32_t queue_id) {
    (void)port;
    (void)queue_id;
    return false;
}

void et_socket_xdp_disable(et_port_t* port) {
    (void)port;
}

bool et_socket_xdp_active(const et_port_t* port) {
    (void)port;
    return false;
}

int et_socket_xdp_send(et_port_t* port, const uint8_t* frame, uint32_t len) {
    (void)port;
    (void)frame;
    (void)len;
    return -1;
}

int et_socket_xdp_send_batch(et_port_t* port, const uint8_t** frames,
                             const uint32_t* lens, uint32_t count) {
    (void)port;
    (void)frames;
    (void)lens;
    (void)count;
    return -1;
}

int et_socket_xdp_recv(et_port_t* port, uint8_t* frame, uint32_t bufsize,
                       uint32_t timeout_us, uint64_t* out_rx_timestamp) {
    (void)port;
    (void)frame;
    (void)bufsize;
    (void)timeout_us;
    (void)out_rx_timestamp;
    return -1;
}

int et_socket_xdp_fill_buffers(et_port_t* port) {
    (void)port;
    return -1;
}

void et_socket_xdp_set_mode(et_port_t* port, et_tx_mode_t mode) {
    (void)port;
    (void)mode;
}

#endif /* TUX_PLATFORM_LINUX */
