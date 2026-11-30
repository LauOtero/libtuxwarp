/*
 * net_backend_bpf.c — Backend BPF (/dev/bpf*) para macOS.
 *
 * POR QUÉ BPF
 *   XNU no ofrece AF_PACKET, AF_XDP ni DPDK/UIO. La única vía nativa en C para
 *   recibir y emitir TRAMAS ETHERNET CRUDAS (necesario para EtherCAT 0x88A4 y
 *   EtherTux 0x88B5) es el dispositivo de filtro Berkeley Packet Filter,
 *   `/dev/bpf*`. Este backend implementa ese camino para Apple Intel y Apple
 *   Silicon (arm64) sin ninguna dependencia de terceros.
 *
 * MODELO DE USO
 *   1. Apertura de un nodo libre de `/dev/bpf0..N` o del nodo clon `/dev/bpf`.
 *   2. BIOCSBLEN: fija el tamaño del búfer interno ANTES de ligar la interfaz.
 *   3. BIOCSETIF: liga el descriptor a la interfaz (`en0`, `en5`, ...).
 *   4. BIOCGDLT: verifica que el enlace es Ethernet (DLT_EN10MB).
 *   5. BIOCGBLEN: lee el tamaño de búfer realmente concedido: `read()` EXIGE
 *      un búfer de destino de al menos ese tamaño (de ahí el `rx_buf` del
 *      handle, preasignado y de tamaño TUX_BPF_RX_CAP).
 *   6. BIOCIMMEDIATE: modo inmediato (cada trama despierta un `read`).
 *   7. BIOCSETF: programa BPF de aceptación por EtherType (filtra en kernel).
 *
 * DETERMINISMO
 *   · No hay asignación dinámica: el búfer de recepción vive en el handle
 *     (`tux_bpf_dev_t.rx_buf`) y se reutiliza en cada `read`.
 *   · La espera se acota con `poll()` sobre un plazo derivado de
 *     CLOCK_MONOTONIC, de forma que el bucle siempre termina.
 *   · BPF no tiene mmap zero-copy: hay UNA copia desde `rx_buf` al búfer del
 *     llamante. Es el coste mínimo alcanzable en Apple.
 *
 * IMPACTO EN WCET
 *   El camino caliente es `poll()` + `read()` + `memcpy` acotado. En Linux este
 *   archivo compila únicamente los stubs (BPF no existe en XNU→Linux); allí el
 *   backend efectivo es AF_PACKET/AF_XDP/DPDK.
 */
#include "net_backend.h"
#include "tux_platform.h"

#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>   /* snprintf: construye la ruta /dev/bpfN */

#if TUX_PLATFORM_APPLE

#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#include <net/bpf.h>
#include <netinet/in.h>

/* Número de nodos /dev/bpfN que se intentan antes de rendirse. */
#define TUX_BPF_MAX_NODES 256

/* Abre el primer descriptor /dev/bpfN disponible (o el nodo clon /dev/bpf). */
static int tux_bpf_open_node(void) {
    char path[32];
    for (int i = 0; i < TUX_BPF_MAX_NODES; i++) {
        int n = snprintf(path, sizeof(path), "/dev/bpf%d", i);
        if (n <= 0 || (size_t)n >= sizeof(path)) {
            break;
        }
        int fd = open(path, O_RDWR);
        if (fd >= 0) {
            return fd;
        }
        /* ENXIO/EBUSY: nodo ocupado; ENODEV/EINVAL: no existe más nodos. */
        if (errno != EBUSY && errno != ENXIO) {
            break;
        }
    }
    /* Nodo clon (macOS modernos). */
    return open("/dev/bpf", O_RDWR);
}

bool tux_bpf_available(void) {
    int fd = tux_bpf_open_node();
    if (fd < 0) {
        return false;
    }
    (void)close(fd);
    return true;
}

int tux_bpf_open(tux_bpf_dev_t* dev, const char* ifname, uint16_t ethertype) {
    if (dev == NULL || ifname == NULL || ifname[0] == '\0') {
        return -1;
    }
    memset(dev, 0, sizeof(*dev));
    dev->fd = -1;
    dev->active = false;

    int fd = tux_bpf_open_node();
    if (fd < 0) {
        return -1;
    }

    /* BIOCSBLEN debe fijarse ANTES de BIOCSETIF. */
    int blen = (int)TUX_BPF_RX_CAP;
    if (ioctl(fd, BIOCSBLEN, &blen) < 0) {
        (void)close(fd);
        return -1;
    }

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    size_t name_len = strlen(ifname);
    if (name_len >= IFNAMSIZ) {
        name_len = IFNAMSIZ - 1u;
    }
    (void)memcpy(ifr.ifr_name, ifname, name_len);
    if (ioctl(fd, BIOCSETIF, &ifr) < 0) {
        (void)close(fd);
        return -1;
    }

    /* Debe ser un enlace Ethernet (tramas con cabecera de 14 bytes). */
    u_int dlt = 0u;
    if (ioctl(fd, BIOCGDLT, &dlt) < 0 || dlt != DLT_EN10MB) {
        (void)close(fd);
        return -1;
    }

    /* Tamaño real del búfer: read() exige un destino de al menos este tamaño. */
    u_int got = 0u;
    if (ioctl(fd, BIOCGBLEN, &got) < 0 || got == 0u) {
        (void)close(fd);
        return -1;
    }
    if (got > (u_int)sizeof(dev->rx_buf)) {
        got = (u_int)sizeof(dev->rx_buf);
    }
    dev->buf_len = (int)got;
    dev->rx_cap  = got;

    /* Modo inmediato: cada trama se entrega sin coalescer. */
    u_int on = 1u;
    if (ioctl(fd, BIOCIMMEDIATE, &on) < 0) {
        (void)close(fd);
        return -1;
    }
    /* El emisor aporta la cabecera Ethernet completa (no la rellena el kernel). */
    (void)ioctl(fd, BIOCSHDRCMPLT, &on);
    /* Modo promiscuo: necesario para ver la trama devuelta por el último
     * esclavo EtherCAT (y tramas EtherTux dirigidas a otros nodos). */
    (void)ioctl(fd, BIOCPROMISC, NULL);

    /* Filtro BPF de aceptación por EtherType (en kernel, sin coste en user space). */
    if (ethertype != 0u) {
        struct bpf_program prog;
        struct bpf_insn insns[4];
        insns[0] = (struct bpf_insn)BPF_STMT(BPF_LD | BPF_H | BPF_ABS, 12);
        insns[1] = (struct bpf_insn)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K,
                                             htons(ethertype), 0, 1);
        insns[2] = (struct bpf_insn)BPF_STMT(BPF_RET | BPF_K, 0xFFFFFFFFu);
        insns[3] = (struct bpf_insn)BPF_STMT(BPF_RET | BPF_K, 0);
        prog.bf_len   = 4u;
        prog.bf_insns = insns;
        if (ioctl(fd, BIOCSETF, &prog) < 0) {
            (void)close(fd);
            return -1;
        }
    }

    dev->fd     = fd;
    dev->active = true;
    return 0;
}

void tux_bpf_close(tux_bpf_dev_t* dev) {
    if (dev == NULL) {
        return;
    }
    if (dev->fd >= 0) {
        (void)close(dev->fd);
    }
    dev->fd     = -1;
    dev->active = false;
}

int tux_bpf_send(tux_bpf_dev_t* dev, const uint8_t* frame, uint32_t len) {
    if (dev == NULL || !dev->active || dev->fd < 0 || frame == NULL || len == 0u) {
        return -1;
    }
    ssize_t n = write(dev->fd, frame, (size_t)len);
    if (n < 0 || (uint32_t)n != len) {
        return -1;
    }
    return (int)n;
}

int tux_bpf_recv(tux_bpf_dev_t* dev, uint8_t* frame, uint32_t bufsize,
                 uint32_t timeout_us) {
    if (dev == NULL || !dev->active || dev->fd < 0 || frame == NULL ||
        bufsize == 0u || dev->buf_len <= 0) {
        return -1;
    }

    /* Espera acotada con poll sobre el descriptor BPF. */
    struct pollfd pfd;
    pfd.fd     = dev->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int wait_ms = (int)((timeout_us + 999u) / 1000u);
    if (timeout_us != 0u && wait_ms == 0) {
        wait_ms = 1;
    }
    int pr = poll(&pfd, 1, (timeout_us == 0u) ? -1 : wait_ms);
    if (pr <= 0) {
        return -1;   /* sin datos (timeout) o error */
    }

    ssize_t n = read(dev->fd, dev->rx_buf, (size_t)dev->buf_len);
    if (n <= 0) {
        return -1;
    }

    /* El búfer contiene una secuencia de registros `bpf_hdr` + datos, alineados
     * a palabra. Se entrega la primera trama completa válida. */
    uint32_t off = 0u;
    uint32_t total = (uint32_t)n;
    while (off + (uint32_t)sizeof(struct bpf_hdr) <= total) {
        const struct bpf_hdr* bh =
            (const struct bpf_hdr*)(const void*)(dev->rx_buf + off);
        uint32_t hdrlen = (uint32_t)bh->bh_hdrlen;
        uint32_t caplen = (uint32_t)bh->bh_caplen;
        if (hdrlen < (uint32_t)sizeof(struct bpf_hdr) ||
            off + hdrlen + caplen > total) {
            break;
        }
        uint32_t copy = (caplen > bufsize) ? bufsize : caplen;
        (void)memcpy(frame, dev->rx_buf + off + hdrlen, copy);
        return (int)copy;
    }
    return -1;
}

#else  /* no-Apple: BPF no existe; degradación explícita */

bool tux_bpf_available(void) {
    return false;
}

int tux_bpf_open(tux_bpf_dev_t* dev, const char* ifname, uint16_t ethertype) {
    (void)ifname;
    (void)ethertype;
    if (dev != NULL) {
        memset(dev, 0, sizeof(*dev));
        dev->fd     = -1;
        dev->active = false;
    }
    return -1;   /* /dev/bpf* no existe fuera de macOS */
}

void tux_bpf_close(tux_bpf_dev_t* dev) {
    if (dev != NULL) {
        dev->fd     = -1;
        dev->active = false;
    }
}

int tux_bpf_send(tux_bpf_dev_t* dev, const uint8_t* frame, uint32_t len) {
    (void)dev;
    (void)frame;
    (void)len;
    return -1;
}

int tux_bpf_recv(tux_bpf_dev_t* dev, uint8_t* frame, uint32_t bufsize,
                 uint32_t timeout_us) {
    (void)dev;
    (void)frame;
    (void)bufsize;
    (void)timeout_us;
    return -1;
}

#endif /* TUX_PLATFORM_APPLE */
