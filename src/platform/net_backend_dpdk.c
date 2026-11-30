/*
 * net_backend_dpdk.c — Backend DPDK / UIO con carga perezosa por dlopen.
 *
 * FILOSOFÍA
 *   libtuxwarp NO debe ganar una dependencia de enlace con libdpdk. Por eso el
 *   backend DPDK se resuelve con `dlopen()` en runtime:
 *     · `tux_dpdk_available()` intenta cargar `librte_eal.so*` para DETECTAR si
 *       DPDK está instalado, y descarga la biblioteca a continuación.
 *     · Si DPDK no está presente, la capa superior degrada a AF_XDP/AF_PACKET.
 *     · Si las CABECERAS de DPDK estuvieron presentes al compilar
 *       (TUXWARP_HAVE_DPDK), se habilita el datapath real de ráfagas; en caso
 *       contrario el datapath devuelve -1 y solo se conserva la DETECCIÓN.
 *
 * MODELO
 *   EAL es un singleton de proceso y su estado es global; el handle solo
 *   identifica puerto y cola. No hay asignación dinámica en enviar/recibir
 *   (los mbufs provienen de un mempool creado en la apertura).
 *
 * IMPACTO EN WCET
 *   El camino caliente es `rte_eth_tx_burst`/`rte_eth_rx_burst` sobre mbufs
 *   preasignados: sin syscalls, sin bloqueo (poll-mode). Es el mínimo WCET
 *   alcanzable en Linux.
 */
#include "net_backend.h"
#include "tux_platform.h"

#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#if TUX_PLATFORM_LINUX
    #include <dlfcn.h>
    #include <time.h>
#endif

/* ================================================================== */
/* Detección de DPDK (siempre disponible, sin cabeceras de DPDK)        */
/* ================================================================== */

#if TUX_PLATFORM_LINUX

/* Sonames candidatos: DPDK no versiona con un esquema estable, así que se
 * prueban varias versiones ABI conocidas más el nombre sin versión. */
static const char* const k_eal_names[] = {
    "librte_eal.so",
    "librte_eal.so.25", "librte_eal.so.24", "librte_eal.so.23",
    "librte_eal.so.22", "librte_eal.so.21", "librte_eal.so.20",
};
#define K_EAL_NAMES_COUNT (sizeof(k_eal_names) / sizeof(k_eal_names[0]))

bool tux_dpdk_available(void) {
    static int cached = -1;   /* -1 = sin sondear; 0 = no; 1 = sí */
    if (cached >= 0) {
        return cached == 1;
    }
    bool ok = false;
    for (size_t i = 0; i < K_EAL_NAMES_COUNT; i++) {
        void* h = dlopen(k_eal_names[i], RTLD_NOW | RTLD_GLOBAL);
        if (h != NULL) {
            (void)dlclose(h);   /* la detección no retiene la biblioteca */
            ok = true;
            break;
        }
    }
    cached = ok ? 1 : 0;
    return ok;
}

#endif /* TUX_PLATFORM_LINUX */

#if !TUX_PLATFORM_LINUX
bool tux_dpdk_available(void) {
    return false;   /* DPDK/UIO no existen fuera de Linux */
}
#endif

/* ================================================================== */
/* Datapath real (solo con cabeceras DPDK presentes al compilar)        */
/* ================================================================== */

#if TUX_PLATFORM_LINUX && defined(TUXWARP_HAVE_DPDK)

#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_ether.h>

#define TUX_DPDK_MBUF_COUNT    4096u
#define TUX_DPDK_MBUF_CACHE    256u
#define TUX_DPDK_RX_DESC       512u
#define TUX_DPDK_TX_DESC       512u
#define TUX_DPDK_BURST_MAX     32u

/* Estado global (EAL es singleton). No hay malloc en enviar/recibir. */
static bool              s_eal_ready = false;
static struct rte_mempool* s_pool     = NULL;
static uint16_t          s_port_count = 0u;

static int dpdk_eal_ensure(void) {
    if (s_eal_ready) {
        return 0;
    }
    char arg0[] = "libtuxwarp-dpdk";
    char arg1[] = "--log-level";
    char arg2[] = "1";
    char* argv[] = { arg0, arg1, arg2, NULL };
    int argc = 3;
    if (rte_eal_init(argc, argv) < 0) {
        return -1;
    }
    s_port_count = (uint16_t)rte_eth_dev_count_avail();
    s_eal_ready = true;
    return 0;
}

/* Localiza el puerto DPDK cuya MAC coincide con la interfaz solicitada. */
static int dpdk_find_port(const uint8_t mac[6], uint16_t* out_port) {
    for (uint16_t p = 0; p < s_port_count; p++) {
        struct rte_ether_addr ea;
        rte_eth_macaddr_get(p, &ea);
        if (memcmp(ea.addr_bytes, mac, 6) == 0) {
            *out_port = p;
            return 0;
        }
    }
    return -1;
}

int tux_dpdk_open(tux_dpdk_dev_t* dev, const char* ifname,
                  const uint8_t mac[6], uint16_t queue_id) {
    if (dev == NULL || mac == NULL) {
        return -1;
    }
    (void)ifname;
    memset(dev, 0, sizeof(*dev));
    dev->active = false;

    if (dpdk_eal_ensure() != 0) {
        return -1;
    }
    uint16_t port_id = 0u;
    if (dpdk_find_port(mac, &port_id) != 0) {
        return -1;   /* la NIC no está ligada a DPDK */
    }

    if (s_pool == NULL) {
        s_pool = rte_pktmbuf_pool_create("tuxwarp_mbuf", TUX_DPDK_MBUF_COUNT,
                                         TUX_DPDK_MBUF_CACHE, 0,
                                         RTE_MBUF_DEFAULT_BUF_SIZE, (int)rte_socket_id());
        if (s_pool == NULL) {
            return -1;
        }
    }

    struct rte_eth_conf conf;
    memset(&conf, 0, sizeof(conf));
    if (rte_eth_dev_configure(port_id, 1, 1, &conf) < 0) {
        return -1;
    }
    if (rte_eth_rx_queue_setup(port_id, 0, TUX_DPDK_RX_DESC,
                               (unsigned int)rte_eth_dev_socket_id(port_id),
                               NULL, s_pool) < 0) {
        return -1;
    }
    if (rte_eth_tx_queue_setup(port_id, 0, TUX_DPDK_TX_DESC,
                               (unsigned int)rte_eth_dev_socket_id(port_id),
                               NULL) < 0) {
        return -1;
    }
    if (rte_eth_dev_start(port_id) < 0) {
        return -1;
    }
    (void)rte_eth_promiscuous_enable(port_id);

    dev->port_id  = port_id;
    dev->queue_id = queue_id;   /* reservado para multi-cola */
    dev->active   = true;
    return 0;
}

void tux_dpdk_close(tux_dpdk_dev_t* dev) {
    if (dev == NULL || !dev->active) {
        return;
    }
    (void)rte_eth_dev_stop(dev->port_id);
    (void)rte_eth_dev_close(dev->port_id);
    dev->active = false;
}

int tux_dpdk_send(tux_dpdk_dev_t* dev, const uint8_t* frame, uint32_t len) {
    if (dev == NULL || !dev->active || frame == NULL || len == 0u) {
        return -1;
    }
    struct rte_mbuf* m = rte_pktmbuf_alloc(s_pool);
    if (m == NULL) {
        return -1;
    }
    char* dst = rte_pktmbuf_append(m, (uint16_t)len);
    if (dst == NULL) {
        rte_pktmbuf_free(m);
        return -1;
    }
    (void)memcpy(dst, frame, len);
    uint16_t sent = rte_eth_tx_burst(dev->port_id, 0, &m, 1);
    if (sent != 1u) {
        rte_pktmbuf_free(m);
        return -1;
    }
    return (int)len;
}

int tux_dpdk_recv(tux_dpdk_dev_t* dev, uint8_t* frame, uint32_t bufsize,
                  uint32_t timeout_us) {
    if (dev == NULL || !dev->active || frame == NULL || bufsize == 0u) {
        return -1;
    }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t deadline = (uint64_t)ts.tv_sec * 1000000ull +
                        (uint64_t)(ts.tv_nsec / 1000) + timeout_us;
    for (;;) {
        struct rte_mbuf* bufs[TUX_DPDK_BURST_MAX];
        uint16_t n = rte_eth_rx_burst(dev->port_id, 0, bufs, TUX_DPDK_BURST_MAX);
        if (n > 0u) {
            uint32_t plen = rte_pktmbuf_pkt_len(bufs[0]);
            uint32_t copy = (plen > bufsize) ? bufsize : plen;
            (void)memcpy(frame, rte_pktmbuf_mtod(bufs[0], const void*), copy);
            for (uint16_t i = 0; i < n; i++) {
                rte_pktmbuf_free(bufs[i]);
            }
            return (int)copy;
        }
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t now = (uint64_t)ts.tv_sec * 1000000ull +
                       (uint64_t)(ts.tv_nsec / 1000);
        if (now >= deadline) {
            return -1;
        }
    }
}

#else  /* sin cabeceras DPDK: solo detección, datapath degradado */

int tux_dpdk_open(tux_dpdk_dev_t* dev, const char* ifname,
                  const uint8_t mac[6], uint16_t queue_id) {
    (void)ifname;
    (void)mac;
    (void)queue_id;
    if (dev != NULL) {
        memset(dev, 0, sizeof(*dev));
        dev->active = false;
    }
    return -1;   /* datapath no compilado (faltan cabeceras libdpdk) */
}

void tux_dpdk_close(tux_dpdk_dev_t* dev) {
    if (dev != NULL) {
        dev->active = false;
    }
}

int tux_dpdk_send(tux_dpdk_dev_t* dev, const uint8_t* frame, uint32_t len) {
    (void)dev;
    (void)frame;
    (void)len;
    return -1;
}

int tux_dpdk_recv(tux_dpdk_dev_t* dev, uint8_t* frame, uint32_t bufsize,
                  uint32_t timeout_us) {
    (void)dev;
    (void)frame;
    (void)bufsize;
    (void)timeout_us;
    return -1;
}

#endif /* TUXWARP_HAVE_DPDK */
