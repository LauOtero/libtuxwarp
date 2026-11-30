/*
 * et_internal.h — Definiciones internas del protocolo EtherTux.
 *
 * NO es una cabecera pública: solo la usan los módulos de `src/protocols/ethertux/`.
 *
 * Organización de módulos (v0.1.0):
 *   et_frame.c    — serialización/parseo de la cabecera v0.1.0 (26 B) y la PDU (CRC-32/IEEE).
 *   et_fec.c      — gestión de bloques FEC sobre la HAL de Reed-Solomon.
 *   et_qos.c      — token buckets jerárquicos, backpressure y LAPM.
 *   et_sched.c    — planificador time-triggered con ventanas dedicadas.
 *   et_esm.c      — máquina de estados ET-ESM del nodo.
 *   et_sync.c     — ET-Sync (offset/drift) y Monitor de Ventana.
 *   et_topology.c — registro de nodos, ET-WKC, descubrimiento y Hot Connect.
 *   et_mbx.c      — mailbox ET-MBX (segmentación, ACK/NACK, reintentos).
 *   et_flowagg.c  — Flow Aggregator (varios flujos por trama).
 *   et_frm.c      — redundancia lógica de flujo (FRM) y deduplicación.
 *   et_socket.c   — socket AF_PACKET (0x88B5), pacing SO_TXTIME y recepción.
 *   et_master.c   — ciclo de vida, envío/recepción, nodos y heartbeat.
 */
#ifndef ET_INTERNAL_H
#define ET_INTERNAL_H

#include "ethertux.h"
#include "abi.h"
#include "net_backend.h"

#include <stdint.h>
#include <stdbool.h>
#include <net/if.h>

#if TUX_PLATFORM_APPLE
/* Darwin no define sendmmsg()/recvmmsg() ni `struct mmsghdr` (son de Linux).
 * Se aporta una definición binaria-compatible con glibc para preservar el ABI
 * interno del lote. Las rutas que la usan se degradan a -1 en macOS. */
#include <sys/socket.h>
struct mmsghdr {
    struct msghdr msg_hdr;
    unsigned int  msg_len;
};
#endif

/* Número máximo de ranuras del superframe. */
#define ET_MAX_SLOTS 64u

/* Índice hash de nodos del maestro (sondeo lineal acotado). */
#define ET_NODE_HASH_SLOTS  256u
#define ET_NODE_HASH_PROBES 8u

/* ------------------------------------------------------------------ */
/* Q32 fixed-point macros (32.32 format, portable, no __uint128_t) */
/* ------------------------------------------------------------------ */

/* Q32 multiplication: (a × b) >> 32, resulta en valor Q32 */
#define Q32_MUL(a, b)                                    \
    ((uint64_t)(((uint64_t)(a) * (uint64_t)(b)) >> 32))

/* Q32 occupancy: used_burst × inv_burst_q32 >> 32 */
#define Q32_OCCUPANCY_USED(used, inv_burst_q32)        \
    ((uint32_t)(((uint64_t)(used) * (uint64_t)(inv_burst_q32)) >> 32))

/* Q32 rate from bytes/sec: (rate × 2^32) / 1_000_000_000 */
#define Q32_RATE(rate_bytes_per_sec)                     \
    ((uint64_t)(((uint64_t)(rate_bytes_per_sec) << 32) / 1000000000ull))

/* Ventanas del superframe (índices). */
#define ET_WINDOW_CONTROL       0u
#define ET_WINDOW_DETERMINISTIC 1u
#define ET_WINDOW_RATE          2u
#define ET_WINDOW_BEST_EFFORT   3u
#define ET_WINDOW_COUNT         4u

/* Umbrales fijos de backpressure consciente de prioridad (§5.3). */
#define ET_PAUSE_P1_AT 90u
#define ET_PAUSE_P2_AT 95u

#include "ethertux.h"

/* Extender el enum público con modo XDP (valor 3). 
 * Valores deben coincidir con ethertux.h: ET_TX_AUTO=0, ET_TX_SYSCALL=1, ET_TX_RING=2 */
#define ET_TX_XDP 3

/* ------------------------------------------------------------------ */
/* AF_XDP zero-copy structures (definiciones locales para compatibilidad) */
/* ------------------------------------------------------------------ */
#ifndef XDP_UMEM_PGOFF_FILL_RING
#define XDP_UMEM_PGOFF_FILL_RING  (3ULL << 32)
#endif
#ifndef XDP_UMEM_PGOFF_COMPLETION_RING
#define XDP_UMEM_PGOFF_COMPLETION_RING  (4ULL << 32)
#endif
#ifndef XDP_PGOFF_TX_RING
#define XDP_PGOFF_TX_RING  (1ULL << 32)
#endif
#ifndef XDP_PGOFF_RX_RING
#define XDP_PGOFF_RX_RING  (2ULL << 32)
#endif

/* Constante XDP_PROGRAM para kernels antiguos que no la definen. */
#ifndef XDP_PROGRAM
#define XDP_PROGRAM 10  /* SOL_XDP option for program FD */
#endif

/* Estructura xdp_ring simplificada para acceso a anillos mmap. */
struct xdp_ring {
    struct {
        uint64_t producer;
        uint64_t consumer;
        uint64_t desc;
    } tx, rx, fr, cr;
    uint64_t mask;
};

typedef struct {
    int xsk_fd;                    /* socket AF_XDP */
    int prog_fd;                   /* XDP program fd (si se carga) */
    uint32_t queue_id;             /* queue ID para multi-queue */

    /* UMEM (buffers compartidos) */
    void* umem_area;               /* mmap del área UMEM */
    size_t umem_size;              /* tamaño total UMEM */
    uint32_t frame_size;           /* tamaño de cada frame */
    uint32_t frame_headroom;       /* headroom para cabeceras */

    /* Anillos (mapeados via mmap) */
    struct xdp_umem_reg* umem_reg;  /* registro UMEM */
    struct xdp_ring* tx_ring;       /* anillo TX (producer) */
    struct xdp_ring* rx_ring;       /* anillo RX (consumer) */
    struct xdp_ring* fq_ring;       /* fill queue (producer) */
    struct xdp_ring* cq_ring;       /* completion queue (consumer) */

    uint32_t tx_producer;          /* índice productor TX */
    uint32_t rx_consumer;          /* índice consumidor RX */
    uint32_t fq_producer;          /* índice productor FQ */
    uint32_t cq_consumer;          /* índice consumidor CQ */

    bool xdp_active;
} et_xdp_t;

/* Constantes para XDP (compatibilidad con kernels antiguos). */
#define ET_XDP_UMEM_FRAME_SIZE 2048u
#define ET_XDP_UMEM_FRAME_HEADROOM 256u
#define ET_XDP_RING_SIZE 2048u  /* potencia de 2 */

/* ------------------------------------------------------------------ */
/* Puerto de red */
typedef struct {
    int      fd;
    uint8_t  mac[6];
    int      ifindex;
    char     ifname[IF_NAMESIZE];
    bool     txtime_enabled;      /* SO_TXTIME aceptado por la NIC       */

    /* --- Capa unificada de acceso al kernel (net_backend.h) ---
     * `backend` es el mecanismo ÓPTIMO seleccionado en la apertura. send/recv
     * despachan por él sin syscalls adicionales ni asignación dinámica. */
    tux_net_backend_t  backend;   /* backend activo (NONE si no hay)     */
    tux_net_backends_t avail;     /* resultado de la sonda de apertura   */
#if TUX_PLATFORM_LINUX
    tux_dpdk_dev_t     dpdk;      /* handle DPDK/UIO (opcional)          */
#endif
#if TUX_PLATFORM_APPLE
    tux_bpf_dev_t      bpf;       /* handle BPF (/dev/bpf*)              */
#endif

    uint64_t frames_tx;
    uint64_t frames_rx;
    uint64_t bytes_tx;
    uint64_t bytes_rx;

    /* Modo de transmisión actual */
    et_tx_mode_t tx_mode;
    et_tx_mode_t tx_mode_requested;

    /* Anillo de transmisión PACKET_TX_RING (0 si no está activo). */
    uint8_t* tx_ring;             /* mmap del anillo                     */
    size_t   tx_ring_bytes;
    uint32_t tx_frame_size;       /* tp_frame_size                       */
    uint32_t tx_frame_nr;         /* tramas en el anillo (potencia de 2) */
    uint32_t tx_frame_mask;       /* tx_frame_nr - 1: sin módulo          */
    uint32_t tx_head;             /* siguiente ranura candidata          */
    bool     tx_ring_active;
    bool     tx_reserved;         /* ranura reservada pendiente de commit */

    /* AF_XDP zero-copy */
    et_xdp_t xdp;

    /* LAA MAC caché para filtrado de destino rápido (evita CRC-32/IEEE por frame). */
    bool     mac_laa_valid;       /* true cuando mac_laa está sincronizada */
    uint8_t  mac_laa[6];          /* MAC LAA de este nodo (02:00:00:00:ID[15:8]:ID[7:0]) */
} et_port_t;

/* ------------------------------------------------------------------ */
/* QoS                                                                 */
/* ------------------------------------------------------------------ */
typedef struct {
    int64_t  tokens;      /* bytes disponibles                               */
    uint64_t last_ns;     /* instante del último reabastecimiento            */
} et_bucket_t;

struct et_qos {
    et_qos_config_t cfg;
    et_bucket_t               tb[ET_PRIORITIES];
    uint8_t                   eff[ET_PRIORITIES];  /* LAPM         */
    bool                      lapm_active;
    uint64_t                  last_refill_ns;    /* lazy refill: último refill completo */
    uint64_t                  last_lazy_ns;      /* último refill lazy individual */
    /* Coeficientes fijos (Q32) para no dividir en el camino caliente. */
    uint64_t                  rate_q32[ET_PRIORITIES];      /* B/ns × 2^32 */
    uint64_t                  inv_burst_q32[ET_PRIORITIES]; /* 100/burst × 2^32 */
    et_qos_stats_t  stats;
};

/* ------------------------------------------------------------------ */
/* Planificador                                                        */
/* ------------------------------------------------------------------ */
struct et_sched {
    uint32_t           cycle_ns;
    uint64_t           link_bps;
    uint64_t           cycle_recip;   /* magia para `now % cycle_ns` sin idiv */
    uint32_t           window_ns[ET_WINDOW_COUNT];
    et_slot_t slots[ET_MAX_SLOTS];
    uint32_t           slot_count;
};

/* ------------------------------------------------------------------ */
/* FEC                                                                 */
/* ------------------------------------------------------------------ */
struct et_fec {
    uint8_t k;
    uint8_t n;
};

/* ------------------------------------------------------------------ */
/* Maestro                                                             */
/* ------------------------------------------------------------------ */
struct et_master {
    et_port_t port;
    bool      is_open;

    uint64_t  link_bps;
    uint32_t  cycle_ns;

    et_qos_t*   qos;    /* propio                              */
    et_fec_t*   fec;    /* propio; NULL = sin FEC              */
    et_sched_t* sched;  /* NO propio                           */

    /* Módulos v0.1.0 asociados (NO propios; NULL = no integrado). */
    et_topology_t* topo;
    et_sync_t*     sync;
    et_esm_t*      esm;
    et_mbx_t*      mbx;
    et_frm_t*      frm;

    et_node_t nodes[ET_MAX_NODES];
    uint32_t            node_count;
    uint8_t             node_hash[ET_NODE_HASH_SLOTS];  /* índice+1, 0 = vacío */

    /* ID local determinista (Nivel 2): NULL = esquema desactivado. */
    et_aalid_t* aalid;
    uint16_t              local_id;      /* ET_LOCAL_ID_NONE si no hay */

    uint32_t seq[ET_MAX_FLOWS + 1u];
    uint16_t block_seq;
    uint16_t last_wkc;

    uint8_t  tx_frame[ET_MAX_FRAME];
    uint8_t  rx_frame[ET_MAX_FRAME];
    uint8_t  aux[ET_MAX_PAYLOAD];   /* cargas agregadas / mailbox */
    uint8_t  fec_parity[ET_MAX_PAYLOAD * (RS_MAX_N - 1)]; /* buffer FEC pre-asignado */

    et_master_stats_t stats;
};

/* ------------------------------------------------------------------ */
/* Esclavo                                                             */
/* ------------------------------------------------------------------ */
struct et_slave {
    et_port_t    port;
    bool         is_open;

    uint64_t     link_bps;
    et_slave_stats_t stats;
    et_state_t   esm_state;
};

/* ------------------------------------------------------------------ */
/* et_socket.c                                                         */
/* ------------------------------------------------------------------ */
status_t et_socket_open(et_port_t* port, const char* ifname);
void     et_socket_close(et_port_t* port);
int      et_socket_send(et_port_t* port, const uint8_t* frame, uint32_t len);
int      et_socket_send_iov(et_port_t* port, const void* hdr, uint32_t hdr_len,
                            const void* payload, uint32_t payload_len);
int      et_socket_send_batch(et_port_t* port, struct mmsghdr* msgs, uint32_t count);
int      et_socket_send_at(et_port_t* port, const uint8_t* frame, uint32_t len,
                           uint64_t deadline_ns);
int      et_socket_recv(et_port_t* port, uint8_t* frame, uint32_t bufsize,
                       uint32_t timeout_us, uint64_t* out_rx_timestamp);
bool     et_socket_txtime_enabled(const et_port_t* port);
/** Velocidad del enlace en bps desde sysfs; 0 si no se puede leer. */
uint64_t et_socket_link_bps(const char* ifname);

/* Anillo de transmisión sin llamada al sistema por trama (PACKET_TX_RING). */
bool     et_socket_tx_ring_enable(et_port_t* port, uint32_t frames);
void     et_socket_tx_ring_disable(et_port_t* port);
bool     et_socket_tx_ring_active(const et_port_t* port);
int      et_socket_tx_ring_kick(et_port_t* port);
int      et_socket_tx_ring_put(et_port_t* port, const uint8_t* frame, uint32_t len);
/** Ranuras del anillo (0 si el anillo no está activo). */
int      et_socket_tx_ring_space(const et_port_t* port);
/* Construcción sin copia: se reserva la ranura, se escribe la trama dentro y se
 * confirma. Evita el memcpy trama→anillo del camino `put`. */
uint8_t* et_socket_tx_reserve(et_port_t* port);
void     et_socket_tx_commit(et_port_t* port, uint32_t len);
void     et_socket_tx_cancel(et_port_t* port);

/* AF_XDP zero-copy API */
bool     et_socket_xdp_enable(et_port_t* port, uint32_t queue_id);
void     et_socket_xdp_disable(et_port_t* port);
bool     et_socket_xdp_active(const et_port_t* port);
int      et_socket_xdp_send(et_port_t* port, const uint8_t* frame, uint32_t len);
int      et_socket_xdp_send_batch(et_port_t* port, const uint8_t** frames, const uint32_t* lens, uint32_t count);
int      et_socket_xdp_recv(et_port_t* port, uint8_t* frame, uint32_t bufsize,
                           uint32_t timeout_us, uint64_t* out_rx_timestamp);
int      et_socket_xdp_fill_buffers(et_port_t* port);
void     et_socket_xdp_set_mode(et_port_t* port, et_tx_mode_t mode);

/* ------------------------------------------------------------------ */
/* et_master.c                                                         */
/* ------------------------------------------------------------------ */

/** Registra/refresca el nodo identificado por su MAC. Devuelve su índice. */
int et_master_touch_node(et_master_t* master, const uint8_t mac[6],
                         uint64_t now_ns);

#endif /* ET_INTERNAL_H */
