# Acceso Ethernet de alto rendimiento en Linux y macOS

**Investigación (I+D+i) y capa unificada de acceso al kernel de `libtuxwarp`**

Este documento completa la investigación sobre el acceso directo a Ethernet de alto
rendimiento en Linux (Ubuntu/Debian, Fedora/RHEL, Arch/CachyOS) y macOS (Apple Intel
x86_64 y Apple Silicon arm64) **y documenta la implementación real que `libtuxwarp`
integra** para EtherCAT y EtherTux.

El objetivo del diseño es unívoco: **acceder al kernel de la forma más eficiente
disponible y degradar de manera determinista y predecible cuando el mecanismo preferido
no está presente**, sin añadir llamadas al sistema ni asignación dinámica al camino
caliente.

---

## Índice

1. [Mecanismos de acceso al kernel: comparativa](#1-mecanismos-de-acceso-al-kernel-comparativa)
2. [La capa unificada de `libtuxwarp` (`net_backend`)](#2-la-capa-unificada-de-libtuxwarp-net_backend)
3. [Orden de eficiencia y algoritmo de degradación](#3-orden-de-eficiencia-y-algoritmo-de-degradación)
4. [Backend DPDK / UIO](#4-backend-dpdk--uio)
5. [Backend AF_XDP (opt-in)](#5-backend-af_xdp-opt-in)
6. [Backend AF_PACKET](#6-backend-af_packet)
7. [Backend BPF (macOS)](#7-backend-bpf-macos)
8. [Integración en los protocolos (EtherCAT y EtherTux)](#8-integración-en-los-protocolos-ethercat-y-ethertux)
9. [Matriz de decisión](#9-matriz-de-decisión)
10. [Determinismo y WCET](#10-determinismo-y-wcet)
11. [Instalación por distribución y arquitectura (Linux)](#11-instalación-por-distribución-y-arquitectura-linux)
12. [Configuración del kernel (Linux)](#12-configuración-del-kernel-linux)
13. [macOS: BPF como única vía nativa](#13-macos-bpf-como-única-vía-nativa)
14. [Sistema de compilación (CMake de `libtuxwarp`)](#14-sistema-de-compilación-cmake-de-libtuxwarp)
15. [Precaución: endianness y acceso no alineado](#15-precaución-endianness-y-acceso-no-alineado)
16. [Validación y mediciones](#16-validación-y-mediciones)
17. [Referencias](#17-referencias)

---

## 1. Mecanismos de acceso al kernel: comparativa

| Mecanismo | Plataforma | Copias por trama | Syscalls en datapath | Requisitos | Disponibilidad |
|-----------|-----------|------------------|----------------------|------------|----------------|
| **DPDK / UIO** | Linux | 0 (poll-mode, DMA directo a userspace) | **Ninguna** | `librte_*`, hugepages, NIC ligada a `vfio-pci`/`uio_pci_generic`, IOMMU o deshabilitado | Opcional (no instalado por defecto) |
| **AF_XDP** | Linux | 0 (zero-copy) o 1 (copy) | `sendto`/`recvfrom` o anillos mmap | Kernel ≥ 4.18, driver con soporte XDP, **programa XDP de redirección** | Opt-in |
| **AF_PACKET** | Linux | 1 | `send`/`recv` (o anillo TX sin syscall de copia) | `CAP_NET_RAW` | **Siempre presente** |
| **BPF** (`/dev/bpf*`) | macOS (XNU) | 1 | `write`/`read` | `chmod/chgrp /dev/bpf*` | Única vía nativa en C |

Puntos clave de la investigación:

- **No existe un único mecanismo óptimo en todas las plataformas.** DPDK/UIO es el
  techo de rendimiento en Linux (bypass total del kernel, sin syscalls), pero exige
  un despliegue específico (hugepages, binding de la NIC) que no está garantizado.
- **macOS no tiene AF_PACKET, AF_XDP ni DPDK/UIO.** XNU prohíbe mapear registros PCI
  desde userspace sin un DriverKit firmado. La única vía nativa en C para tramas
  Ethernet crudas es **BPF** (`/dev/bpf*`).
- Por ello la librería implementa una **capa de selección con degradación ordenada**:
  elige siempre el método más eficiente *disponible* y baja de nivel de forma
  determinista cuando no lo está.

---

## 2. La capa unificada de `libtuxwarp` (`net_backend`)

### 2.1 Ficheros

| Fichero | Responsabilidad |
|---------|-----------------|
| `include/platform/net_backend.h` | Contrato público C-ÁBI (enum de backend, `tux_net_backends_t`, API de sonda/selección, handles DPDK y BPF) |
| `src/platform/net_backend.c` | Sonda de disponibilidad, selección y degradación O(1) |
| `src/platform/net_backend_dpdk.c` | Backend DPDK/UIO con carga perezosa por `dlopen()` |
| `src/platform/net_backend_bpf.c` | Backend BPF (`/dev/bpf*`) para macOS |
| `src/platform/net_probe.c` | Sonda adaptativa de idoneidad de la interfaz (bus, driver, `SO_TXTIME`/TAPRIO); rechaza USB |
| `src/protocols/ethercat/ec_socket.c` | Datapath EtherCAT sobre la capa unificada |
| `src/protocols/ethertux/et_socket.c` | Datapath EtherTux sobre la capa unificada |

### 2.2 Contrato (`net_backend.h`)

El identificador de backend está **ordenado por eficiencia descendente**, de modo que
un índice menor siempre equivale a un mecanismo más eficiente:

```c
typedef enum {
    TUX_NET_BACKEND_NONE      = 0,  /* ningún backend disponible        */
    TUX_NET_BACKEND_DPDK_UIO  = 1,  /* DPDK poll-mode + vfio-pci/uio    */
    TUX_NET_BACKEND_AF_XDP    = 2,  /* AF_XDP zero-copy/copy (Linux)    */
    TUX_NET_BACKEND_AF_PACKET = 3,  /* AF_PACKET crudo (Linux)          */
    TUX_NET_BACKEND_BPF       = 4,  /* /dev/bpf* (macOS)                */
    TUX_NET_BACKEND_COUNT     = 5
} tux_net_backend_t;

#define TUX_NET_BIT(b) (1u << (uint32_t)(b))
```

La sonda `tux_net_backend_probe()` rellena un `tux_net_backends_t` con el estado real
de cada mecanismo:

```c
typedef struct {
    bool     af_packet;      /* socket(AF_PACKET) soportado (Linux)       */
    bool     af_xdp;         /* kernel >= 4.18 y socket(AF_XDP) válido    */
    bool     bpf;            /* /dev/bpf* accesible (macOS)               */
    uint32_t kernel_major;   /* versión del kernel en ejecución           */
    bool     dpdk_libs;      /* librte_eal/librte_ethdev cargables        */
    bool     hugepages;      /* hugepages reservadas + hugetlbfs montada  */
    bool     dpdk_bound;     /* alguna NIC ligada a vfio-pci/uio_pci_generic */
    bool     is_pci;         /* la interfaz es un dispositivo PCI/AXI nativo */
    bool     dpdk_uio;       /* backend DPDK realmente utilizable         */
} tux_net_backends_t;
```

`tux_net_backend_supported_mask()` declara qué backends puede compilar/ejecutar la
plataforma actual:

```c
#if TUX_PLATFORM_LINUX
    return TUX_NET_BIT(DPDK_UIO) | TUX_NET_BIT(AF_XDP) | TUX_NET_BIT(AF_PACKET);
#elif TUX_PLATFORM_APPLE
    return TUX_NET_BIT(BPF);
#else
    return 0u;
#endif
```

### 2.3 Sonda, selección y degradación

- `tux_net_backend_select(avail, supported)` — devuelve el backend **más eficiente**
  disponible que pertenezca a `supported`. **O(1)**, sin IO, sin asignación dinámica.
- `tux_net_backend_degrade(avail, supported, preferred)` — degradación **monótona**:
  parte del backend preferido y solo desciende en eficiencia, nunca asciende.

En Linux la disponibilidad de DPDK se reduce a:

```c
out->dpdk_uio = out->dpdk_libs && out->hugepages && out->is_pci;
```

La sonda se ejecuta **exclusivamente en la fase de apertura del puerto**
(inicialización): no pertenece al camino caliente.

---

## 3. Orden de eficiencia y algoritmo de degradación

La tabla de orden es fija y se recorre con un bucle acotado (sin bucles variables):

```c
static const tux_net_backend_t order[TUX_NET_BACKEND_COUNT - 1] = {
    TUX_NET_BACKEND_DPDK_UIO,    /* índice 0 = mejor  */
    TUX_NET_BACKEND_AF_XDP,
    TUX_NET_BACKEND_AF_PACKET,
    TUX_NET_BACKEND_BPF,
};
```

**Algoritmo de apertura con degradación** (idéntico en EtherCAT y EtherTux): se toma el
conjunto de backends soportados por la plataforma y, en cada iteración, se pide a la
sonda el más eficiente disponible; si su apertura falla, se **descarta ese backend**
(`remaining &= ~TUX_NET_BIT(b)`) y se reintenta con el siguiente:

```c
uint32_t remaining = et_supported_mask();
for (tux_net_backend_t b = tux_net_backend_select(&port->avail, remaining);
     b != TUX_NET_BACKEND_NONE;
     b = tux_net_backend_select(&port->avail, remaining)) {

    if (b == TUX_NET_BACKEND_DPDK_UIO) {
        if (tux_dpdk_open(&port->dpdk, ifname, port->mac, 0u) == 0) {
            port->backend = b; return SUCCESS;
        }
    } else if (b == TUX_NET_BACKEND_AF_PACKET) {
        if (et_open_af_packet(port, ifname) == SUCCESS) {
            port->backend = b; return SUCCESS;
        }
    } else if (b == TUX_NET_BACKEND_BPF) {
        if (tux_bpf_open(&port->bpf, ifname, ET_ETHERTYPE) == 0) {
            port->backend = b; return SUCCESS;
        }
    }
    remaining &= ~TUX_NET_BIT(b);   /* descarta el backend fallido */
}
return ERROR_IO;
```

Escalera efectiva por plataforma:

- **Linux:** `DPDK/UIO` → `AF_XDP` → `AF_PACKET` (suelo garantizado con `CAP_NET_RAW`).
- **macOS:** `BPF` (única vía, siempre que `/dev/bpf*` sea accesible).

---

## 4. Backend DPDK / UIO

**Filosofía.** `libtuxwarp` **no** adquiere una dependencia de enlace con `libdpdk`. El
enlace se resuelve en runtime con `dlopen()`:

- `tux_dpdk_available()` intenta cargar `librte_eal.so*` (varios sonames ABI conocidos
  más el nombre sin versión); si lo consigue, **descarga inmediatamente** la biblioteca
  (la detección no la retiene). El resultado se **cachea** (sonda única).
- Si DPDK no está presente, la capa superior degrada a AF_XDP/AF_PACKET.
- Si las **cabeceras** de DPDK estuvieron presentes al compilar (`TUXWARP_HAVE_DPDK`),
  se compila el datapath real de ráfagas; en caso contrario el datapath devuelve `-1`
  y solo se conserva la **detección** (degradación explícita, nunca error de enlace).

**Modelo.** EAL es un *singleton* de proceso y su estado es global; el handle
`tux_dpdk_dev_t` solo identifica puerto y cola:

```c
typedef struct {
    uint16_t port_id;
    uint16_t queue_id;
    bool     active;
} tux_dpdk_dev_t;
```

**Datapath real** (con `TUXWARP_HAVE_DPDK`):

1. `rte_eal_init()` una sola vez (`s_eal_ready`), con `--log-level 1`.
2. Localización del puerto DPDK por **coincidencia de MAC** con la interfaz solicitada.
3. Mempool de mbufs preasignado: `rte_pktmbuf_pool_create("tuxwarp_mbuf", 4096, 256, 0, ...)`.
4. `rte_eth_dev_configure` + `rte_eth_rx_queue_setup` (512 desc.) + `rte_eth_tx_queue_setup`
   (512 desc.) + `rte_eth_dev_start` + modo promiscuo.
5. Envío/recepción por ráfagas: `rte_eth_tx_burst` / `rte_eth_rx_burst` (máx. 32 mbufs).

**Sin asignación dinámica en el camino caliente:** los mbufs provienen del mempool
creado en la apertura; `tux_dpdk_send`/`tux_dpdk_recv` no llaman a `malloc`.

**Configuración previa del operador (Linux):**

```bash
# Hugepages
echo 512 | sudo tee /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages
sudo mkdir -p /dev/hugepages && sudo mount -t hugetlbfs nodev /dev/hugepages

# vfio-pci (con IOMMU) o uio_pci_generic (sin IOMMU / arm64 embebido)
sudo modprobe vfio-pci            # IOMMU activo
sudo modprobe uio && sudo modprobe uio_pci_generic   # sin IOMMU

# Binding de la NIC
sudo ip link set <interfaz> down
sudo dpdk-devbind.py --bind=uio_pci_generic <direccion_PCI>
```

> Requiere reconstruir la librería con las cabeceras de DPDK para habilitar el
> datapath de ráfagas real; sin ellas la detección sigue funcionando y la selección
> degrada automáticamente.

---

## 5. Backend AF_XDP (opt-in)

AF_XDP es el mecanismo más eficiente en Linux **después** de DPDK, pero necesita que el
operador cargue un **programa XDP de redirección** hacia el socket (el `XSKMAP`). La
librería no carga ese programa, de modo que activar el socket sin él daría un socket
que no recibe nada.

**Decisión de diseño:** AF_XDP **se excluye de la selección automática** y permanece
como **optimización OPT-IN** (`et_socket_xdp_enable` / `ec_*_xdp_enable`). Cuando está
activo, el datapath lo prefiere sobre todos los demás.

**Arquitectura implementada:**

- **UMEM**: área de memoria compartida (`mmap`) con frames de tamaño fijo
  (`ET_XDP_UMEM_FRAME_SIZE = 2048`, headroom `256`, `ET_XDP_RING_SIZE = 2048`).
- Anillos comunicados por `mmap`:
  - **Fill Queue (FQ)**: userspace → kernel (buffers libres para RX).
  - **Completion Queue (CQ)**: kernel → userspace (buffers TX completados).
  - **TX Ring**: userspace → kernel (descriptores a enviar).
  - **RX Ring**: kernel → userspace (descriptores recibidos).
- Registro del UMEM con `XDP_UMEM_REG`; offset de anillos con `XDP_MMAP_OFFSETS`.
- Se arranca en modo **copy** (`XDP_COPY`) para no exigir UMEM zero-copy al primer uso.
- `AF_XDP` se define como `44` cuando las cabeceras no lo aportan.

Se considera disponible cuando el kernel es ≥ 4.18 y `socket(AF_XDP, ...)` funciona o
falla con `EPERM`/`EACCES` (capacidad presente, privilegios ausentes).

---

## 6. Backend AF_PACKET

Es el **suelo de la degradación** en Linux: universal y siempre disponible con
`CAP_NET_RAW`. La apertura (`et_open_af_packet`) configura todo lo necesario para baja
latencia y determinismo:

| Ajuste | Efecto |
|--------|--------|
| `socket(AF_PACKET, SOCK_RAW, htons(0x88A4/0x88B5))` + `bind` a `sll_ifindex` | Socket crudo filtrado por EtherType |
| `PACKET_ADD_MEMBERSHIP` con `PACKET_MR_PROMISC` | Modo promiscuo (ver tramas de todos los nodos) |
| `PACKET_ADD_MEMBERSHIP` con `PACKET_MR_MULTICAST` (FF:FF:…) | Suscripción a difusión |
| `PACKET_QDISC_BYPASS` | Elude la disciplina de colas del kernel (menos latencia/jitter) |
| `SO_PRIORITY = 6` | Selección de cola de hardware |
| `PACKET_TIMESTAMP` (`RX_HARDWARE \| SOFTWARE \| RAW_HARDWARE`) | Timestamps de recepción |
| `SO_BUSY_POLL = 25` y `SO_PREFER_BUSY_POLL` | Sondeo ocupado acotado en el driver |
| `SO_TXTIME` (`CLOCK_MONOTONIC`) | **Pacing por hardware** (Launch Time / ETF); se degrada si no está (`txtime_enabled`) |
| `SO_RCVBUF = 1 MiB` | Absorción de ráfagas en recepción |

**Anillo de transmisión `PACKET_TX_RING`:** opcional (`et_socket_tx_ring_enable`). Permite
enviar sin copia trama→kernel y sin una syscall por trama:

- Ranuras de `ET_TX_RING_FRAME_BYTES = 2048` bytes, número potencia de 2 → `tx_head` sin
  módulo (`tx_frame_mask`).
- Estados `TP_STATUS_SEND_REQUEST` / `TP_STATUS_AVAILABLE` con `tpacket_hdr`.
- `et_socket_tx_reserve` / `_commit` / `_cancel`: construcción **sin copia** (se reserva
  la ranura, se escribe la trama dentro y se confirma).
- `et_socket_tx_ring_kick`: un único `send` solicita el envío de todas las ranuras
  marcadas (`MSG_DONTWAIT`).

**Pacing (`et_socket_send_at`)**: usa `SO_TXTIME` + `SCM_TXTIME` en el `cmsghdr` **solo**
cuando el backend es AF_PACKET (sin XDP activo) y `txtime_enabled` es verdadero; en
cualquier otro caso cae a `et_socket_send`.

**Lotes**: `et_socket_send_batch` usa las ranuras del anillo + un *kick* o `sendmmsg`;
`et_socket_send_iov` usa `iovec`/`sendmsg` en AF_PACKET.

---

## 7. Backend BPF (macOS)

**Por qué BPF.** XNU no ofrece AF_PACKET, AF_XDP ni DPDK/UIO. La única vía nativa en C
para recibir y emitir **tramas Ethernet crudas** (necesario para EtherCAT `0x88A4` y
EtherTux `0x88B5`) es `/dev/bpf*`. El backend funciona en **Apple Intel (x86_64)** y
**Apple Silicon (arm64)** sin dependencias de terceros.

**Secuencia de apertura (orden obligatorio):**

1. `open()` de un nodo libre `/dev/bpf0..N` o del nodo clon `/dev/bpf`.
2. `BIOCSBLEN` — fija el tamaño del búfer interno **antes** de ligar la interfaz.
3. `BIOCSETIF` — liga el descriptor a la interfaz (`en0`, `en5`, …).
4. `BIOCGDLT` — verifica que el enlace es Ethernet (`DLT_EN10MB`).
5. `BIOCGBLEN` — lee el tamaño de búfer realmente concedido. **`read()` exige un búfer
   de destino de al menos ese tamaño** (de ahí el `rx_buf` preasignado del handle).
6. `BIOCIMMEDIATE` — modo inmediato (cada trama despierta un `read`, sin coalescer).
7. `BIOCSHDRCMPLT` — el emisor aporta la cabecera Ethernet completa.
8. `BIOCPROMISC` — modo promiscuo (necesario para ver la trama del último esclavo
   EtherCAT y las tramas EtherTux dirigidas a otros nodos).
9. `BIOCSETF` — programa BPF de aceptación por EtherType que **filtra en el kernel**:

```
LD   H  ABS 12                 ; EtherType en la cabecera Ethernet
JEQ  K      htons(ethertype)   ; ¿coincide?
RET  K      0xFFFFFFFF         ; sí → aceptar toda la trama
RET  K      0                     ; no → descartar
```

**Handle** (búfer de recepción preasignado, sin asignación dinámica):

```c
#define TUX_BPF_RX_CAP 32768u
typedef struct {
    int      fd;
    int      buf_len;   /* tamaño configurado con BIOCSBLEN */
    uint32_t rx_cap;    /* capacidad de rx_buf              */
    bool     active;
    uint8_t  rx_buf[TUX_BPF_RX_CAP];
} tux_bpf_dev_t;
```

**Recepción.** La espera se acota con `poll()` sobre un plazo derivado de
`CLOCK_MONOTONIC`. `read()` devuelve una secuencia de registros `bpf_hdr` + datos
alineados a palabra; se entrega la primera trama completa válida. **BPF no tiene mmap
zero-copy:** hay **una** copia desde `rx_buf` al búfer del llamante — el coste mínimo
alcanzable en Apple.

---

## 8. Integración en los protocolos (EtherCAT y EtherTux)

Ambos protocolos comparten la capa de selección/degradación. El puerto de red incorpora
el estado del backend:

```c
typedef struct {
    int fd;
    uint8_t mac[6];
    int ifindex;
    char ifname[IF_NAMESIZE];
    bool txtime_enabled;

    /* --- Capa unificada de acceso al kernel --- */
    tux_net_backend_t  backend;   /* backend activo (NONE si no hay) */
    tux_net_backends_t avail;     /* resultado de la sonda            */
#if TUX_PLATFORM_LINUX
    tux_dpdk_dev_t     dpdk;
#endif
#if TUX_PLATFORM_APPLE
    tux_bpf_dev_t      bpf;
#endif
    /* … */
} et_port_t;   /* análogo en ec_port_t */
```

**Despacho del datapath** — `send`/`recv` conmutan por prioridad:

1. **AF_XDP** activo (`xdp_active`) → anillos zero-copy/copy.
2. **DPDK/UIO** → `tux_dpdk_send` / `tux_dpdk_recv`.
3. **BPF** (macOS) → `tux_bpf_send` / `tux_bpf_recv`.
4. **AF_PACKET** → anillo TX (`_tx_ring_put` + *kick*) o `send()`; recepción `recvmsg()`
   con `MSG_DONTWAIT`, timestamps y validación de EtherType/longitud.

La API pública de los protocolos (`et_master_open`, `et_socket_send_at`, `_send_iov`,
`_send_batch`, `et_socket_recv`, …) **no cambia**: la capa es interna. Por eso la
selección de backend no rompe contratos ni el ABI (`0x000100`).

---

## 9. Matriz de decisión

| Plataforma | 1.ª opción | 2.ª | 3.ª (suelo) |
|-----------|-----------|-----|-------------|
| Linux (NIC PCI + hugepages + `librte_*`) | **DPDK/UIO** | AF_XDP (opt-in) | AF_PACKET |
| Linux (host común, sin DPDK) | AF_XDP (opt-in) | **AF_PACKET** | — |
| macOS Intel / Apple Silicon | **BPF** | — | — |

Reglas:

- La degradación **nunca asciende** de eficiencia.
- El backend efectivo se decide **una vez** en la apertura del puerto.
- Si no hay ningún backend disponible, `et_socket_open`/`ec_open_link` devuelven
  `ERROR_IO` (no se inventa un camino de datos).

---

## 10. Determinismo y WCET

- **Cero asignación dinámica en el camino caliente**: los mbufs (DPDK), el UMEM/anillos
  (AF_XDP), las ranuras del anillo (AF_PACKET) y el `rx_buf` (BPF) se reservan en la
  apertura.
- **Sonda y selección fuera del datapath**: `tux_net_backend_probe` solo en
  inicialización; `select`/`degrade` son O(1) sin syscalls.
- **Bucles acotados**: la recepción de DPDK usa un *deadline* monótono; BPF usa `poll()`
  con plazo; la degradación recorre una tabla fija.
- **Impacto del WCET por backend**: DPDK poll-mode (mínimo, sin syscalls) < AF_XDP
  (anillos mmap) < AF_PACKET (a lo sumo una syscall por lote con el anillo) < BPF
  (`poll`+`read`+`memcpy` acotado).
- **Reloj:** `CLOCK_MONOTONIC` en todas las rutas de temporización.

---

## 11. Instalación por distribución y arquitectura (Linux)

DPDK soporta x86_64 (SSE/AVX) y arm64/aarch64 (NEON: Raspberry Pi 4/5, Jetson,
NXP i.MX8/9).

| Distribución | Comando | Notas |
|--------------|---------|-------|
| Debian / Ubuntu | `sudo apt update && sudo apt install build-essential pkg-config libdpdk-dev dpdk` | Incluye cabeceras (`rte_*.h`), librerías y `dpdk-devbind.py` |
| Fedora / RHEL / Rocky | `sudo dnf install gcc make pkgconf-pkg-config dpdk-devel dpdk-tools` | En RHEL/Rocky habilitar el repo **CRB** (CodeReady Builder) |
| Arch Linux / CachyOS | `sudo pacman -S base-devel pkgconf dpdk` | CachyOS instala paquetes optimizados (x86-64-v3/v4) |

**CachyOS:** especialmente preparado para tiempo real/baja latencia:

- Kernel RT/BORE: `sudo pacman -S linux-cachyos-rt-bore linux-cachyos-rt-bore-headers`.
- Compilación: `pkg-config --cflags libdpdk` ya inyecta `-march=native` o
  `-march=x86-64-v3`, aprovechando los registros vectoriales en `rte_memcpy`.

> Recordatorio: instalar DPDK **no** basta; ver §12 (hugepages y binding) y reconstruir
> `libtuxwarp` con las cabeceras presentes para habilitar el datapath de ráfagas.

---

## 12. Configuración del kernel (Linux)

```bash
# 1. Hugepages
echo 512 | sudo tee /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages
sudo mkdir -p /dev/hugepages && sudo mount -t hugetlbfs nodev /dev/hugepages

# 2. Módulo UIO o VFIO
sudo modprobe vfio-pci                                 # x86_64 con IOMMU
sudo modprobe uio && sudo modprobe uio_pci_generic     # sin IOMMU / arm64

# 3. Vincular la NIC
sudo ip link set <interfaz> down
sudo dpdk-devbind.py --bind=uio_pci_generic <direccion_PCI>
```

La librería **no exige** esta configuración: si DPDK no está listo, degrada sola.

---

## 13. macOS: BPF como única vía nativa

En macOS no existen DPDK, UIO ni hugepages: XNU prohíbe mapear registros PCI desde
espacio de usuario sin un DriverKit de Apple firmado. Tanto en Mac Intel (x86_64) como
en Apple Silicon (arm64, M1–M4), la vía nativa en C para tramas crudas EtherCAT/EtherTux
es **BPF** (`/dev/bpf*`), implementada en `src/platform/net_backend_bpf.c` (§7).

**Preparación del entorno:**

```bash
# 1. Compilador C (clang) y cabeceras del sistema
xcode-select --install

# 2. Acceso a /dev/bpf*
sudo chmod 660 /dev/bpf*
sudo chgrp staff /dev/bpf*
```

**Diferencias de arquitectura (x86_64 vs arm64):**

- **Alineación de memoria:** Apple Silicon (arm64) tiene líneas de caché de **128 bytes**
  (frente a 64 en x86_64). Para alinear estructuras críticas, usar macros condicionales
  (`#if defined(__arm64__) && defined(__APPLE__)`).
- **Adaptador de red:** en Macs sin RJ45 integrado, el adaptador USB-C/Thunderbolt suele
  aparecer como `en4`, `en5` o `en6` (verificar con `ifconfig`).

---

## 14. Sistema de compilación (CMake de `libtuxwarp`)

El proyecto no usa un `Makefile` artesanal: emplea **CMake** multiplataforma y
multi-arquitectura, y un script de ensamblado del SDK.

```bash
# Configurar y compilar (nativo)
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTS=ON
cmake --build build --parallel

# Ejecutar la suite
ctest --test-dir build --output-on-failure

# Regenerar el SDK (headers + librerías) por arquitectura
./build-all.sh --arch=linux-x86_64
./build-all.sh --headers-only --arch=linux-arm64,apple-x86_64,apple-arm64
```

El script `build-all.sh` compila `linux-x86_64` (nativo), `linux-arm64`, `apple-arm64` y
`apple-x86_64` (estos últimos vía OSXCross, auto-detectado), y ensambla:

- `sdk/lib/<arch>/` — `libtuxwarp.so`, `.so.0`, `.so.0.1.0` (o `.dylib`).
- `sdk/include/<arch>/` — headers públicos (estructura completa de `include/`).
- `sdk/share/cmake/` — módulos find-package.
- `sdk/package.json`, `sdk/README.md`.

**Banderas estrictas** del proyecto (compilación limpia obligatoria):
`-Wall -Wextra -Werror -Wpedantic`. Para pruebas en host se recomienda además
`-fsanitize=undefined,address`.

**Habilitación del datapath DPDK:** se activa cuando las cabeceras de DPDK están
presentes al compilar (`TUXWARP_HAVE_DPDK`). Si no, el archivo
`src/platform/net_backend_dpdk.c` compila solo los *stubs* y la **detección** sigue
funcionando.

Ejemplo de `Makefile` mínimo **ilustrativo** para un consumidor externo (no es el build
del proyecto):

```makefile
CC = gcc
CFLAGS = -O3 -Wall -Wextra -std=c11
UNAME_S := $(shell uname -s)

SRCS = main.c
TARGET = ethercat_node

ifeq ($(UNAME_S),Linux)
    SRCS += net_dpdk.c
    CFLAGS += $(shell pkg-config --cflags libdpdk)
    LDFLAGS += $(shell pkg-config --libs libdpdk)
endif
ifeq ($(UNAME_S),Darwin)
    CC = clang
    SRCS += net_bpf.c
    CFLAGS += -march=native
endif

all:
	$(CC) $(CFLAGS) $(SRCS) -o $(TARGET) $(LDFLAGS)

clean:
	rm -f $(TARGET)
```

---

## 15. Precaución: endianness y acceso no alineado

- **Orden de bytes (endianness):** x86_64 y arm64 (Linux y macOS) operan en
  *little-endian*, y el protocolo **EtherCAT** también usa little-endian en sus cabeceras
  y datagramas. **Sin embargo**, el campo **EtherType** (`0x88A4` EtherCAT, `0x88B5`
  EtherTux) en la cabecera Ethernet es **big-endian**: usar `htons(0x88A4)`.
- **Punteros no alineados:** en x86_64, desreferenciar un `uint32_t*` en un offset impar
  funciona; en algunos arm64 con `-O3`, un acceso no alineado puede provocar **SIGBUS**.
  Usar siempre `__attribute__((packed))` en las estructuras de protocolo o `memcpy` para
  leer valores de 16/32/64 bits desde el búfer de red.

---

## 16. Validación y mediciones

**Entorno de validación (host de referencia):**

- Kernel: `7.3.5-1-cachyos-rt-bore` (RT-BORE), `x86_64`, 16 núcleos.
- Compilador: GCC `16.2.1`; CMake + `ctest`.
- DPDK: **no instalado** (`librte_eal`: 0 coincidencias; `HugePages_Total: 0`; 0 NIC
  ligadas a `vfio-pci`/`uio_pci_generic`).
- Cabeceras AF_XDP: presentes (`/usr/include/linux/if_xdp.h`).

**Resultado de la sonda en este host:**

| Sonda | Valor |
|-------|-------|
| `dpdk_libs` | `false` |
| `hugepages` | `false` |
| `dpdk_bound` | `false` |
| `dpdk_uio` | `false` |
| `af_packet` | `true` |
| `af_xdp` | `true` (kernel ≥ 4.18; opt-in) |
| **Backend seleccionado** | **AF_PACKET** (suelo garantizado) |

Esto confirma la tesis del diseño: en un host sin DPDK desplegado, la librería
**degrada automáticamente a AF_PACKET** sin intervención y sin fallo de apertura.

**Estado de compilación y pruebas:**

- Build release: **exit 0**, 13 objetivos construidos, **sin warnings** con `-Werror`.
- `ctest`: **11/11 pruebas superadas** (`.33 s`), incl. `test_ethertux`,
  `test_ethertux_v010` (que ejercita `et_master_open_auto(m, "lo")`), `test_network`,
  `test_multi_nic`, `test_resilience`, `test_rt`, `test_lockfree`.
- SDK regenerado: **24 headers × 4 arquitecturas** (`linux-x86_64`, `linux-arm64`,
  `apple-x86_64`, `apple-arm64`) y `libtuxwarp.so.0.1.0` actualizada.

> Nota: no se incluyen cifras de latencia medidas por backend para no fabricar datos; la
> comparación del §1 es cualitativa (estructura de copias y syscalls), que es la que
> determina el orden de eficiencia garantizado por la capa.

---

## 17. Referencias

- Especificación EtherCAT (`0x88A4`) — ETG.1000.
- Especificación EtherTux interna de `libtuxwarp` (`ET_ETHERTYPE = 0x88B5`).
- DPDK — *Programmer's Guide* (EAL, mbuf, ethdev, poll-mode drivers, `vfio-pci`/`uio_pci_generic`).
- Linux `Documentation/networking/af_xdp.rst` y `Documentation/networking/packet_mmap.rst`.
- `linux/if_packet.h` (`PACKET_TX_RING`, `PACKET_QDISC_BYPASS`), `linux/net_tstamp.h`
  (`SO_TXTIME`, `SCM_TXTIME`).
- macOS `bpf(4)` y `net/bpf.h` (`BIOCSBLEN`, `BIOCSETIF`, `BIOCGBLEN`, `BIOCIMMEDIATE`,
  `BIOCPROMISC`, `BIOCSETF`).
- `docs/no/implementar_soporte_eth.md` (§4.2 — sonda adaptativa de idoneidad).
