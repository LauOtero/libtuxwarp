/*
 * net_backend.h — Capa unificada de acceso a la red con degradación ordenada.
 *
 * PROPÓSITO
 *   Concentrar en un único contrato la elección del mecanismo de acceso al
 *   kernel para el datapath de EtherCAT y EtherTux. El objetivo es usar SIEMPRE
 *   el método más eficiente disponible en la plataforma y DEGRADAR de forma
 *   determinista y predecible cuando el método preferido no está disponible.
 *
 * ORDEN DE PREFERENCIA (de mayor a menor eficiencia)
 *   Linux
 *     1. DPDK / UIO  — poll-mode puro, bypass total del kernel (vfio-pci o
 *                      uio_pci_generic + hugepages). Cargado con dlopen para
 *                      NO añadir dependencia de enlace a la biblioteca.
 *     2. AF_XDP      — zero-copy/copy por anillo compartido con el kernel
 *                      (requiere kernel >= 4.18 y driver con soporte XDP).
 *     3. AF_PACKET   — socket crudo universal (siempre disponible con
 *                      CAP_NET_RAW). Es el suelo de la degradación en Linux.
 *   Apple / macOS
 *     4. BPF         — /dev/bpf*: única vía nativa en C para tramas Ethernet
 *                      crudas (no existen AF_PACKET ni DPDK/UIO en XNU).
 *
 * REGLAS DE DETERMINISMO
 *   · La sonda (tux_net_backend_probe) solo se invoca en la fase de apertura
 *     del puerto (inicialización): NO pertenece al camino caliente.
 *   · tux_net_backend_select/degrade son O(1) sin syscalls y sin asignación
 *     dinámica: pueden llamarse en cualquier momento.
 *   · Ningún backend asigna memoria dinámica en las rutas de envío/recepción.
 *
 * IMPACTO EN WCET
 *   La selección es una comparación de máscaras de bits (constante). El coste
 *   por trama depende exclusivamente del backend elegido; esta capa no añade
 *   ninguna llamada al sistema al datapath.
 */
#ifndef TUXWARP_NET_BACKEND_H
#define TUXWARP_NET_BACKEND_H

#include "api/abi.h"

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Identificadores de backend (orden = eficiencia descendente)         */
/* ------------------------------------------------------------------ */
typedef enum {
    TUX_NET_BACKEND_NONE      = 0,  /* ningún backend disponible        */
    TUX_NET_BACKEND_DPDK_UIO  = 1,  /* DPDK poll-mode + vfio-pci/uio    */
    TUX_NET_BACKEND_AF_XDP    = 2,  /* AF_XDP zero-copy/copy (Linux)    */
    TUX_NET_BACKEND_AF_PACKET = 3,  /* AF_PACKET crudo (Linux)          */
    TUX_NET_BACKEND_BPF       = 4,  /* /dev/bpf* (macOS)                */
    TUX_NET_BACKEND_COUNT     = 5
} tux_net_backend_t;

/* Bitmask por backend, para declarar el conjunto soportado por un protocolo. */
#define TUX_NET_BIT(b) (1u << (uint32_t)(b))

/* ------------------------------------------------------------------ */
/* Disponibilidad de backends para una interfaz                        */
/* ------------------------------------------------------------------ */
typedef struct {
    /* --- Sondas de plataforma (siempre presentes) --- */
    bool     af_packet;      /* socket(AF_PACKET) soportado (Linux)       */
    bool     af_xdp;         /* kernel >= 4.18 y socket(AF_XDP) válido    */
    bool     bpf;            /* /dev/bpf* accesible (macOS)               */
    uint32_t kernel_major;   /* versión del kernel en ejecución           */

    /* --- DPDK / UIO (Linux) --- */
    bool     dpdk_libs;      /* librte_eal/librte_ethdev cargables        */
    bool     hugepages;      /* hugepages reservadas + hugetlbfs montada  */
    bool     dpdk_bound;     /* alguna NIC ligada a vfio-pci/uio_pci_generic */
    bool     is_pci;         /* la interfaz es un dispositivo PCI/AXI nativo */
    bool     dpdk_uio;       /* backend DPDK realmente utilizable         */
} tux_net_backends_t;

/*
 * tux_net_backend_probe() — Detecta qué backends son utilizables en `ifname`.
 *
 * Realiza solo comprobaciones de apertura (dlopen de librte_*, apertura de
 * prueba de /dev/bpf*, socket(AF_XDP) de prueba, lectura de sysfs). NO abre el
 * datapath real. Debe invocarse en la fase de inicialización, nunca por trama.
 *
 * Devuelve 0 si `out` quedó relleno, -1 si los parámetros son inválidos.
 */
API int tux_net_backend_probe(const char* ifname, tux_net_backends_t* out);

/*
 * tux_net_backend_select() — Devuelve el backend MÁS EFICIENTE disponible que
 * pertenezca a `supported` (máscara de bits TUX_NET_BIT(...)). O(1), sin IO.
 * Devuelve TUX_NET_BACKEND_NONE si ninguno sirve.
 */
API tux_net_backend_t tux_net_backend_select(const tux_net_backends_t* avail,
                                             uint32_t supported);

/*
 * tux_net_backend_degrade() — Aplica la degradación ordenada partiendo de un
 * backend preferido. Si `preferred` está disponible y soportado, lo devuelve;
 * en caso contrario devuelve el siguiente más eficiente disponible. O(1).
 */
API tux_net_backend_t tux_net_backend_degrade(const tux_net_backends_t* avail,
                                              uint32_t supported,
                                              tux_net_backend_t preferred);

/* ¿Está `b` disponible según `avail`? O(1), sin IO. */
API bool tux_net_backend_available(const tux_net_backends_t* avail,
                                   tux_net_backend_t b);

/* Nombre estable del backend ("dpdk-uio", "af_xdp", "af_packet", "bpf", "none"). */
API const char* tux_net_backend_name(tux_net_backend_t backend);

/* Máscara de backends soportados por la plataforma actual (compilación). */
API uint32_t tux_net_backend_supported_mask(void);

/* ------------------------------------------------------------------ */
/* Backend DPDK / UIO (Linux; dlopen opcional en runtime)              */
/* ------------------------------------------------------------------ */
/*
 * El estado de DPDK es GLOBAL al proceso (EAL es un singleton), de modo que
 * este handle solo identifica el puerto y la cola. Las funciones internas se
 * resuelven con dlopen la primera vez (sin dependencia de enlace de build).
 * Si las cabeceras de DPDK no estaban presentes al compilar, el datapath se
 * compila como degradación (ERROR_NOTSUP) pero la DISPONIBILIDAD sigue
 * detectándose en runtime.
 */
typedef struct {
    uint16_t port_id;
    uint16_t queue_id;
    bool     active;
} tux_dpdk_dev_t;

API bool tux_dpdk_available(void);
API int  tux_dpdk_open(tux_dpdk_dev_t* dev, const char* ifname,
                       const uint8_t mac[6], uint16_t queue_id);
API void tux_dpdk_close(tux_dpdk_dev_t* dev);
API int  tux_dpdk_send(tux_dpdk_dev_t* dev, const uint8_t* frame, uint32_t len);
API int  tux_dpdk_recv(tux_dpdk_dev_t* dev, uint8_t* frame, uint32_t bufsize,
                       uint32_t timeout_us);

/* ------------------------------------------------------------------ */
/* Backend BPF (macOS; /dev/bpf*)                                      */
/* ------------------------------------------------------------------ */
/*
 * `read()` sobre /dev/bpf* en XNU EXIGE un búfer de al menos el tamaño fijado
 * con BIOCSBLEN, por lo que cada puerto mantiene su propio búfer de recepción
 * preasignado (sin asignación dinámica). No existe mmap zero-copy en BPF, de
 * modo que la trama se copia una vez desde este búfer al búfer del llamante.
 */
#define TUX_BPF_RX_CAP 32768u

typedef struct {
    int      fd;
    int      buf_len;   /* tamaño configurado con BIOCSBLEN            */
    uint32_t rx_cap;    /* capacidad de `rx_buf`                       */
    bool     active;
    uint8_t  rx_buf[TUX_BPF_RX_CAP];
} tux_bpf_dev_t;

API bool tux_bpf_available(void);
API int  tux_bpf_open(tux_bpf_dev_t* dev, const char* ifname, uint16_t ethertype);
API void tux_bpf_close(tux_bpf_dev_t* dev);
API int  tux_bpf_send(tux_bpf_dev_t* dev, const uint8_t* frame, uint32_t len);
API int  tux_bpf_recv(tux_bpf_dev_t* dev, uint8_t* frame, uint32_t bufsize,
                      uint32_t timeout_us);

#ifdef __cplusplus
}
#endif

#endif /* TUXWARP_NET_BACKEND_H */
