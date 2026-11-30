# Informe de Arquitectura — libtuxwarp

**Versión de la biblioteca:** 0.1.0 (`VERSION_STRING`, ABI numérico `0x000100`)
**ABI verificada:** 444 símbolos dinámicos definidos (`nm -D --defined-only` sobre `libtuxwarp.so.0.1.0`: 442 funciones `T` + 2 tablas `D`)
**Lenguaje:** C11 — determinista, sin asignación dinámica en rutas críticas
**Última revisión de este informe:** 2026-11-28

> **Qué es este documento.** Referencia única de *qué sabe hacer* `libtuxwarp`, cómo se invoca
> (C y Mojo FFI) y cómo se integra en el ecosistema TuxRT. Sirve tanto para diseño como para
> aprendizaje. Complementos: [`API.md`](API.md), [`MANUAL_TECNICO.md`](MANUAL_TECNICO.md),
> [`ACELERACION_HARDWARE_HAL.md`](ACELERACION_HARDWARE_HAL.md) y
> [`../docs/architecture/ARQUITECTURA_PROTOCOLO_HOST_MCU.md`](../../docs/architecture/ARQUITECTURA_PROTOCOLO_HOST_MCU.md)
> (enlace host↔MCU sobre esta biblioteca y `libtuxrt_core`).

---

## 1. Visión general

`libtuxwarp` es el proveedor de **red determinista** de TuxRT: Ethernet de tiempo real con dos
protocolos mutuamente excluyentes por instancia, **EtherCAT** (EtherType `0x88A4`) y **EtherTux**
(EtherType `0x88B5`), más la HAL de plataforma que ambos comparten (acceso al kernel, IRQ,
energía, reloj rápido, aceleración por hardware y memoria/concurrencia).

Se compila como `libtuxwarp.so.0.1.0` (SONAME `libtuxwarp.so.0`) y expone una **ABI C estable**
con visibilidad oculta por defecto: solo lo marcado con `API` sale del objeto.

**Delimitación importante (verificada en el árbol actual):**

| Capacidad | Dónde vive |
| --- | --- |
| EtherCAT maestro, EtherTux maestro/esclavo, capa de adaptadores/SIRC multi-NIC | `libtuxwarp` |
| Selección de backend de red (DPDK/UIO → AF_XDP → AF_PACKET → BPF) | `libtuxwarp` (`platform/net_backend*`) |
| HAL de hardware: IRQ/SMI, energía, reloj rápido, aceleración, memoria | `libtuxwarp` |
| Scheduler RT de TuxRT, movimiento, IPC genérico, resiliencia USS/KARES, DB, transporte UART/CAN/SPI/I2C/RS485 | `libtuxrt_core` |
| Orquestación, plugins, configuración StrictYAML, enlace host↔MCU | `tuxrt` (Mojo) |

`libtuxwarp` es **autocontenida**: no enlaza ni conoce `libtuxrt_core`. Sus únicas dependencias de
sistema son `Threads`, `libm` y `libdl`. El puente con el resto del ecosistema es el consumidor
(Mojo FFI o C), que decide qué hacer con los eventos (`bridge_*`).

### Estructura del árbol

```
libtuxwarp/
├── include/                     # cabeceras (espejo de src/)
│   ├── api/          abi.h, rt.h, resilience.h, bounded.h,
│   │                 transport.h, tuxrt.h, kernel_info.h
│   ├── concurrency/  ring.h, mpmc.h, obs.h, tuxwarp_sched.h
│   ├── hardware/     hwaccel.h, irq.h, power.h, fastclock.h, kernel.h
│   ├── libtuxwarp/   libtuxwarp.h          # paraguas + runtime core
│   ├── memory/       mem.h
│   ├── platform/     tux_platform.h, net_backend.h, tuxrtd_client.h, tuxrtd_proto.h
│   ├── protocols/    ethercat.h, ethertux.h, protocol.h
│   └── simd/         simd.h
├── src/                         # implementaciones (sin .h junto al .c)
│   ├── core/         core.c, mem.c, sched.c, rt.c, resilience.c, obs.c
│   ├── platform/     tux_platform.c, kernel.c, net_probe.c,
│   │                 net_backend.c, net_backend_dpdk.c, net_backend_bpf.c,
│   │                 tuxrtd_client.c
│   ├── hardware/     irq.c, power.c, fastclock.c
│   ├── hwaccel/      hwaccel.c
│   ├── transport/    transport.c, transport_ethercat.c, transport_ethertux.c
│   ├── protocols/    protocol.c
│   │   ├── ethercat/ ec_frame.c, ec_socket.c, ec_master.c, ec_slave.c,
│   │   │             ec_dc.c, ec_mailbox.c
│   │   └── ethertux/ et_frame.c, et_fec.c, et_qos.c, et_sched.c, et_esm.c,
│   │                 et_sync.c, et_topology.c, et_mbx.c, et_flowagg.c,
│   │                 et_frm.c, et_aalid.c, et_socket.c, et_master.c, et_slave.c
│   ├── simd/         simd.c
│   ├── integration/  bridge.c
│   └── benchmark/    benchmark.c
├── sdk/                         # SDK publicado (headers+libs por arquitectura)
│   ├── include/linux-x86_64/, include/linux-riscv64/
│   ├── lib/linux-x86_64/, lib/linux-riscv64/
│   ├── share/cmake/libtuxwarp.cmake, package.json, README.md
├── tests/                       # 12 suites C
├── tools/benchmark.c
└── examples/mojo/               # wrappers de referencia
```

### Convenciones

- **C11 estricto** con `-Wall -Wextra -Wpedantic -Werror`. Se silencian únicamente
  `-Wno-unused-function` (helpers SIMD/ECC no invocados en todas las rutas) y
  `-Wno-unused-parameter` (firmas de callback ABI).
- `-fvisibility=hidden` + macro `API` (`__attribute__((visibility("default")))`).
- **Binario portable**: la `.so` se compila con la ISA base de la arquitectura
  (x86-64 SSE2, AArch64 NEON, RV64 GC) y cada ruta acelerada se aísla con
  `__attribute__((target(...)))`, seleccionada en runtime (`hwaccel_init`, `simd_init`).
  Nunca se deriva ISA del host de compilación.
- En Linux, `-fno-semantic-interposition` + `-Wl,-Bsymbolic-functions` eliminan la frontera
  PLT intra-biblioteca del datapath (sin cambiar la ABI).
- **ABI aditiva**: solo se añade al final; no se renumeran errores ni se mueven tipos.

---

## 2. Inventario verificado de símbolos

Conteo por prefijo (444 símbolos dinámicos definidos):

| Prefijo | Nº | Subsistema | Prefijo | Nº | Subsistema |
| --- | --- | --- | --- | --- | --- |
| `et_*` | 171 | EtherTux (tramas, FEC, QoS, ESM, sync, topología, MBX, FRM, AALID, maestro/esclavo) | `ec_*` | 51 | Maestro EtherCAT (tramas, bus, DC, SDO) |
| `tuxwarp_*` | 48 | ABI umbrella (init/eventos/benchmark), SIRC multi-NIC, adaptadores, cliente tuxrtd | `tux_*` | 16 | Backend de red unificado |
| `crc32_*` | 12 | CRC-32/Ethernet (variantes y backends) | `mem_pool_*` | 11 | Pools pre-asignados |
| `hist_*` | 10 | Histograma de latencia (WCET medido) | `watchdog_*` | 9 | Watchdog SW y HW |
| `crc32c_*` | 8 | CRC-32C Castagnoli | `sched_*` | 8 | RT-1/RT-4 (deadline, FIFO, aislamiento) |
| `power_*` | 8 | Energía (DMA latency, governor, turbo) | `simd_*` | 7 | memcpy/batch-zero vectorizados |
| `irq_*` | 6 | Afinidad de IRQ y SMI | `wal_*` | 6 | Write-Ahead Log |
| `kernel_*` | 5 | Sonda de kernel | `snapshot_*` | 5 | Snapshot A/B con seqlock |
| `fastclock_*` | 4 | Reloj rápido (TSC/CNTVCT) | `tick_*` | 4 | Tick por `timerfd` |
| `counters_*` | 4 | Contadores de observabilidad | `bridge_*` | 4 | Puente de eventos genérico |
| `protocol_*` | 4 | Selección EtherCAT/EtherTux | `golden_*` | 3 | Golden image atómica |
| `trace_*` | 3 | `trace_marker` (ftrace) | `hwaccel_*` | 3 | Dispatch de aceleración |
| `selftest_*` | 2 | Autotest lock-free | `rs_*` | 2 | Reed-Solomon |
| `tx_*` | 2 | Timestamps de TX por hardware | `hw_caps*` | 2 | Capacidades de aceleración |
| `net_probe` | 1 | Sonda de capacidades de NIC | | | |

> Tablas de datos exportadas (tipo `D`): `tuxwarp_transport_ethercat_vtable` y
> `tuxwarp_transport_ethertux_vtable`. Para el listado exacto:
> `nm -D --defined-only libtuxwarp.so | grep -E ' (T|D) '`.

---

## 3. Modelo de errores

`libtuxwarp` usa **dos dominios** explícitos y no los mezcla:

### 3.1 `status_t` — protocolos y runtime (`libtuxwarp.h`)

| Código | Valor | Uso típico |
| --- | --- | --- |
| `SUCCESS` | 0 | Éxito. |
| `ERROR_INIT` | -1 | Fallo de inicialización. |
| `ERROR_MEMORY` | -2 | Sin memoria (solo en inicialización). |
| `ERROR_CPU` | -3 | Afinidad/CPU no válida. |
| `ERROR_TIMEOUT` | -4 | *Deadline* vencido. |
| `ERROR_INVALID` | -5 | Argumento inválido. |
| `ERROR_NO_HARDWARE` | -6 | Hardware/interfaz ausente. |
| `ERROR_NOTSUP` | -7 | No soportado en este kernel/HW. |
| `ERROR_STATE` | -8 | Estado inválido para la operación. |
| `ERROR_IO` | -9 | Error de E/S. |
| `ERROR_CORRUPT` | -10 | Corrupción de integridad (CRC/ECC). |
| `ERROR_FULL` | -11 | Recurso lleno (cola/ring). |
| `ERROR_BACKPRESSURE` | -12 | El productor debe reducir la tasa. |
| `ERROR_DROPPED` | -13 | Descartada por política *best-effort*. |
| `ERROR_NOTFOUND` | -14 | Nodo/flujo/canal no registrado. |

### 3.2 `tuxwarp_err_t` — capa de transporte/SIRC (`api/transport.h`)

Replica los códigos `errno` habituales (`-1`…`-12`) y añade:

| Código | Valor | Uso típico |
| --- | --- | --- |
| `TUXWARP_ERR_NOT_INITIALIZED` | -1000 | Subsistema no inicializado. |
| `TUXWARP_ERR_ALREADY_RUNNING` | -1001 | Ya en ejecución. |
| `TUXWARP_ERR_CONFIG_INVALID` | -1002 | Configuración inválida. |
| `TUXWARP_ERR_HARDWARE_FAULT` | -1003 | Fallo hardware. |
| `TUXWARP_ERR_RT_VIOLATION` | -1004 | *Deadline miss* / inversión de prioridad. |
| `TUXWARP_ERR_SYNC_LOST` | -1005 | Pérdida de sincronía. |
| `TUXWARP_ERR_PLUGIN_LOAD` / `_API_MISMATCH` | -1006 / -1007 | Carga o ABI de plugin. |
| `TUXWARP_ERR_BACKPRESSURE` | -1028 | Productor debe esperar. |
| `TUXWARP_ERR_DROPPED` | -1029 | Trama descartada por política. |

**Regla de frontera:** el consumidor Mojo mapea ambos dominios a su propia clasificación
(`WARP_SUCCESS`, `WARP_ERROR_*`, `WARP_SIRC_ERR_*`) sin reinterpretar valores. Los *handles*
opacos se devuelven como puntero o `NULL` (en Mojo, `Optional[Pointer[...]]`).

---

## 4. Tiempo, planificación y sincronía

### 4.1 Reloj y tick

- `get_timestamp_ns()` — reloj monótono (ns) del runtime.
- `fastclock_init()/fastclock_now_ns()/fastclock_hz()/fastclock_available()` — lectura de un
  contador de alta frecuencia (TSC en x86, `CNTVCT_EL0` en ARM) con calibración; degrada a
  `clock_gettime` si no está disponible.
- `tick_init(tick, period_ns)/tick_fd/tick_wait/tick_destroy` — tick periódico por `timerfd`
  (RT-8): bloqueo sin *busy-wait*.
- `tuxwarp_now_ns()` (inline en `api/transport.h`) — `CLOCK_MONOTONIC_RAW` para la capa SIRC.

### 4.2 Planificación RT

```c
typedef struct { uint64_t runtime_ns, deadline_ns, period_ns; int cpu; } deadline_attr_t;
bool       sched_deadline_supported(void);
status_t   sched_set_deadline_current(const deadline_attr_t* attr);  /* SCHED_DEADLINE */
status_t   sched_set_fifo_current(int priority);                     /* SCHED_FIFO 1..99 */
status_t   sched_set_affinity_current(int cpu);
int        sched_online_cpus(void);
```

**Aislamiento verificado (RT-4):**

```c
typedef struct { bool isolcpus, nohz_full, rcu_nocbs; uint32_t num_isolated;
                 int isolated[MAX_CPUS]; bool strict_ok; } isolation_t;
status_t sched_isolation_probe(isolation_t* out);
bool     sched_cpu_is_isolated(const isolation_t* iso, int cpu);
void     sched_isolation_print(const isolation_t* iso);
```

### 4.3 Latencia medida y watchdog

- `hist_t` (64 *buckets*, prefijo incremental, recíproco para evitar `idiv`) con
  `hist_init/record/percentile_ns/wcet_ns/best_ns/mean_ns/stddev_ns`.
- Watchdog software `watchdog_t` (`last_kick_ns` atómico) y **watchdog de hardware**
  `/dev/watchdog` (`watchdog_hw_open/pet/close`). `pet()` es una escritura de 1 byte
  (~0.5–2 µs): se invoca desde el hilo de supervisión, nunca en el bucle de datos.
- `watchdog_hw_available()` comprueba presencia sin armar el temporizador.

### 4.4 Sincronía de red

- **EtherCAT DC** (`ec_master_config_dc`, `ec_master_sync0/sync01`, `ec_master_dc_time`):
  mide retardos de propagación y activa SYNC0/SYNC1 con periodo y *shift*.
- **EtherTux ET-Sync** (`et_sync_*`): offset estimado por RTT, reportes calibrados
  (`et_sync_build_calibrated/parse_calibrated`) y deriva en ppb (`et_sync_drift_ppb`).

---

## 5. Comunicación: transporte y protocolos

```
          ┌────────────────────────────────────────────────────────────┐
          │                     Consumidor (Mojo / C)                  │
          └───────────────┬───────────────────────────┬────────────────┘
                          │ tuxwarp_transport_*       │ ec_* / et_* (PDO/SDO)
          ┌───────────────▼───────────────┐   ┌───────▼────────────────┐
          │  Adaptador + SIRC multi-NIC   │   │  Protocolos nativos     │
          │  (vtable, salud, failover)    │   │  EtherCAT   EtherTux    │
          └───────────────┬───────────────┘   └───────┬────────────────┘
                          │                           │
                  ┌───────▼───────────────────────────▼───────┐
                  │      net_backend (DPDK → AF_XDP →         │
                  │                   AF_PACKET | BPF)        │
                  └───────────────────┬───────────────────────┘
                                      │
                              Kernel / NIC / switch
```

### 5.1 Capa unificada de acceso a la red (`platform/net_backend.h`)

Elige **siempre** el mecanismo más eficiente disponible y degrada de forma determinista:

| Orden | Backend | Plataforma | Requisitos |
| --- | --- | --- | --- |
| 1 | `TUX_NET_BACKEND_DPDK_UIO` | Linux | `librte_*` + hugepages + NIC ligada a `vfio-pci`/`uio_pci_generic` |
| 2 | `TUX_NET_BACKEND_AF_XDP` | Linux ≥ 4.18 | `socket(AF_XDP)` y driver con XDP |
| 3 | `TUX_NET_BACKEND_AF_PACKET` | Linux | `CAP_NET_RAW` |
| 4 | `TUX_NET_BACKEND_BPF` | macOS | `/dev/bpf*` |

```c
typedef struct { bool af_packet, af_xdp, bpf; uint32_t kernel_major;
                 bool dpdk_libs, hugepages, dpdk_bound, is_pci, dpdk_uio; } tux_net_backends_t;
int              tux_net_backend_probe(const char* ifname, tux_net_backends_t* out); /* solo init */
tux_net_backend_t tux_net_backend_select(const tux_net_backends_t*, uint32_t supported_mask);
tux_net_backend_t tux_net_backend_degrade(const tux_net_backends_t*, uint32_t, tux_net_backend_t preferred);
bool             tux_net_backend_available(const tux_net_backends_t*, tux_net_backend_t);
const char*      tux_net_backend_name(tux_net_backend_t);
uint32_t         tux_net_backend_supported_mask(void);
```

Datapath DPDK (`tux_dpdk_*`) y BPF (`tux_bpf_*`) exponen `open/send/recv/close`. El backend BPF
mantiene un búfer de recepción preasignado de 32 KiB (`TUX_BPF_RX_CAP`) porque XNU exige que
`read()` reciba al menos el tamaño fijado con `BIOCSBLEN`. **Ningún backend asigna memoria en
envío/recepción**; la sonda solo se ejecuta en la apertura.

### 5.2 Adaptador de transporte y SIRC multi-NIC (`api/transport.h`)

```c
typedef struct {
    tuxwarp_transport_type_t type;         /* USB/UART/CAN/ETHERCAT/SPI/I2C/ETHERTUX */
    const char* device_path;               /* "enp2s0", "can0", ...                 */
    uint32_t baudrate, bitrate;
    bool flow_control, enable_failover;
    tuxwarp_transport_type_t fallback_type;
    const char* fallback_device;
    bool enable_multi_nic;
    double load_balance_threshold;         /* 0.0–1.0 */
    uint32_t priority;
    tuxwarp_nic_mode_t operation_mode;     /* master/esclavo EtherTux */
} tuxwarp_transport_adapter_config_t;

typedef struct {
    uint32_t abi_version;
    tuxwarp_err_t (*open)(tuxwarp_transport_adapter_t*);
    tuxwarp_err_t (*close)(tuxwarp_transport_adapter_t*);
    tuxwarp_err_t (*send)(tuxwarp_transport_adapter_t*, const uint8_t*, size_t, tuxwarp_timestamp_ns_t);
    tuxwarp_err_t (*recv)(tuxwarp_transport_adapter_t*, uint8_t*, size_t*, tuxwarp_timestamp_ns_t);
    tuxwarp_err_t (*flush)(tuxwarp_transport_adapter_t*);
    tuxwarp_err_t (*get_stats)(tuxwarp_transport_adapter_t*, void*);
    void         (*destroy)(tuxwarp_transport_adapter_t*);
    tuxwarp_err_t (*activate)(tuxwarp_transport_adapter_t*);    /* multi-NIC */
    tuxwarp_err_t (*deactivate)(tuxwarp_transport_adapter_t*);
} tuxwarp_transport_vtable_t;
```

**Fábrica de adaptadores (implementada en 0.1.0).** Cierra el acceso desde FFI sin construir la
vtable a mano y resuelve el bus por tipo con despacho O(1):

```c
const tuxwarp_transport_vtable_t* tuxwarp_transport_vtable(tuxwarp_transport_type_t type);
tuxwarp_err_t tuxwarp_transport_adapter_create(const tuxwarp_transport_adapter_config_t* cfg,
                                               tuxwarp_transport_adapter_t** out);
tuxwarp_err_t tuxwarp_transport_adapter_open/close(adapter);
tuxwarp_err_t tuxwarp_transport_adapter_send(adapter, data, len, deadline_ns);
tuxwarp_err_t tuxwarp_transport_adapter_recv(adapter, buf, &len, deadline_ns);
tuxwarp_err_t tuxwarp_transport_adapter_flush(adapter);
void          tuxwarp_transport_adapter_destroy(adapter);
```

- `ETHERCAT` y `ETHERTUX` son los únicos tipos con backend en esta biblioteca; el resto devuelve
  `TUXWARP_ERR_NOSYS` (pertenecen a `libtuxrt_core`).
- `create` es la única ruta que reserva memoria (`calloc`); inicializa el mutex de salud y el
  estado CB. `destroy` llama a `vtable->destroy` y libera el adaptador.
- Los wrappers añaden comprobación de puntero + una llamada indirecta (WCET O(1)).

**SIRC multi-NIC** (`struct tuxwarp_sirc_t`, definido en el header):

```c
typedef struct {
    uint32_t max_adapters;
    tuxwarp_load_balance_algo_t load_balance_algo;  /* RR, weighted, rate, adaptive, least-latency, qpolicy */
    bool enable_load_balancing, enable_failover;
    uint64_t health_check_interval_ns;
    double health_threshold_error_rate;
    uint32_t failure_threshold, recovery_timeout_ms, priority;
} tuxwarp_sirc_multi_nic_config_t;
```

Incluye *fast path* lock-free (`tuxwarp_sirc_fast_t`: `primary`, `adapters[]`, `adapter_count`
atómicos y `priority_map[6][16]`), salud con *circuit breaker* `CLOSED/OPEN/HALF_OPEN`, y API de
multi-NIC: `tuxwarp_sirc_create_multi`, `send_multi(_priority)`, `recv_multi`, `update_multi_health`,
`activate/deactivate_adapter`, `get_multi_stats`, `prepare_failover`,
`is_failover_ready`, `failover_to_interface`, `set_load_balance_algo`,
`get_aggregate_stats`, `enumerate_interfaces`, `reset_multi_health`, `destroy_multi`.
Registro legacy: `tuxwarp_sirc_register_transport(sirc, cfg, vtable)` y los atajos
`tuxwarp_sirc_register_ethertux/ethercat`.

### 5.3 EtherCAT (`protocols/ethercat.h`)

Maestro **autónomo** sobre `AF_PACKET` (EtherType `0x88A4`), sin SOEM ni IgH.

```
Maestro ──► [ETH 14B][EC 2B][datagrama(s): cmd idx adp ado len irq data wkc]...FCS
   ▲                                                        │
   └──────────────── esclavas en anillo (auto-incremento) ◄──┘
```

| Grupo | API principal |
| --- | --- |
| Interfaces | `ec_interface_count/ec_interface/ec_interface_index` |
| Tramas puras (testeables sin HW) | `ec_datagram_build/parse`, `ec_frame_header` |
| Ciclo de vida | `ec_master_create/open/open_redundant/close/destroy/is_open/interface/set_timeout` |
| Escaneo y mapa | `ec_master_scan/config_init/config_map/slave_count/slave/iomap/iomap_size` |
| Registros ESC | `ec_master_read_reg/write_reg`, `fp_read/fp_write`, `broadcast_read/write` |
| Datos de proceso | `ec_master_lrw/lrd/lwr` |
| Estado AL | `read_state/request_state/statecheck/write_state/request_all_states` |
| Relojes distribuidos | `config_dc/sync0/sync01/dc_time`, `armw/frmw` |
| Ciclo PDO | `send_processdata/receive_processdata` |
| Buzón CoE | `ec_master_sdo_read/sdo_write` |
| Diagnóstico | `working_counter/expected_wkc/frames_sent/frames_lost` |
| Crudo | `ec_master_send/recv` |

Límites: `EC_MAX_SLAVES=64`, `EC_MAX_FRAME=1518`, `EC_MAX_DATAGRAM_DATA=1024`, `EC_MAX_SM=8`,
`EC_MAX_FMMU=4`, `EC_MAX_MAILBOX=256`, `EC_MAX_INTERFACES=16`.
Comandos: `APRD/APWR/APRW/FPRD/FPWR/FPRW/BRD/BWR/BRW/LRD/LWR/LRW/ARMW/FRMW`.
Estados AL: `INIT(1)/PREOP(2)/BOOT(3)/SAFEOP(4)/OP(8)`, con `ACK` OR-eado.
El ciclo de proceso valida el **contador de trabajo** (`WKC`) y acumula `frames_lost` para el
modelo de resiliencia.

**Bring-up del adaptador:** `transport_ethercat.c` ejecuta al abrir
`scan → config_init → config_map → request_all_states(OP)` con un timeout acotado
(`ETHERCAT_OPEN_TIMEOUT_US = 200 ms`), de modo que el IOMap queda poblado antes de operar y
`open()` no puede bloquearse indefinidamente. Es fase de inicialización, no camino caliente.

### 5.4 EtherTux (`protocols/ethertux.h`)

Ethernet comercial determinista (EtherType `0x88B5`), maestro y esclavo.

```
┌──────────────────────── EtherTux ────────────────────────┐
│  ET-QoS (token bucket jerárquico + LAPM)                 │
│  ET-Sched (superframe TT: control, determinista, rate, BE)│
│  ET-FEC (Reed-Solomon k/n)   ET-FRM (redundancia)        │
│  ET-MBX (mailbox)  ET-ESM (estados)  ET-Sync (offset)    │
│  ET-Topology  ET-FlowAgg  ET-AALID (IDs deterministas)   │
└───────────────┬──────────────────────────────────────────┘
                │ AF_PACKET/AF_XDP  ·  cabecera 26 B en el cable
                ▼
           NIC comercial / switch estándar
```

| Concepto | Valores |
| --- | --- |
| Cabecera | 26 B en el cable (struct deserializado `et_header_t` de 48 B en memoria) |
| Payload máx. | `ET_MAX_PAYLOAD=1478` |
| Nodos/flujos | `ET_MAX_NODES=64`, `ET_MAX_FLOWS=255` |
| Tipos | `DATA(1) FEC(2) CONTROL(3) SYNC(4) LAPM(5) DISCOVERY(6) SYNC_CALIBRATED(7) STATE_CHANGE(8) MAILBOX_DATA(9) MAILBOX_ACK(10) SYNC_REPORT(11) TOPO_CHECK(12)` |
| Prioridades | `P0` express crítica (≤64 B) … `P5` best-effort |
| Flags | `FEC(0x01) PREEMPTABLE(0x02) EXPRESS(0x04) DISCOVERY(0x08) FRM(0x10)` |
| ESM | `INIT(0) CONFIG(1) SAFE(2) OP(3) FAULT(4)` |

API por módulo:

- **Tramas:** `et_header_build`, `et_pdu_build`, `et_pdu_build_header` (cabecera + CRC sin copiar
  la carga útil), `et_pdu_parse`, `et_crc`, `et_type_name`, `et_wire_frame_bytes`,
  `et_wire_pps`, `et_payload_for_pps`.
- **FEC:** `et_fec_create(k,n)` / `et_fec_create_mode`, `et_fec_encode/decode`,
  `et_fec_overhead_percent`.
- **QoS:** `et_qos_create/destroy/default_config/configure/admit/backpressure/effective_priority/stats/reset_stats`.
- **Scheduler TT:** `et_sched_create/set_windows/add_slot/remove_node/slot_count/slot/cycle_ns/window_at/can_transmit` y `et_tx_time_ns`.
- **Flow Aggregator:** `et_flowagg_build/parse/saved_bytes`.
- **ESM:** `et_esm_create/reset/state/can_transition/request/allows_traffic/build_state_change/parse_state_change/state_from_wire`.
- **Sync:** `et_sync_create/default_config/configure/set_link_delay/process_report/status_of/drift_ppb/stats/build_calibrated/parse_calibrated/build_report/parse_report`.
- **Topología:** `et_topology_create/default_config/configure/upsert/remove/find/count/at/next_free_slot/assign_slot/on_frame/needs_topo_check/tick/hot_connect_due/build_reply/parse_reply`.
- **Mailbox:** `et_mbx_*` (estado, envío, ACK/NACK, reintentos).
- **FRM:** duplicación/redundancia de trama (`ET_FLAG_FRM`).
- **AALID:** `et_aalid_*` (asignación MAC→ID, heartbeat, expiración, persistencia atómica `save/load`).
- **Maestro:** `et_master_create/destroy/open/open_ex/open_auto/close/is_open/interface`,
  `et_master_set_qos/set_fec/attach_scheduler/attach_topology/attach_sync/attach_esm/attach_mbx/attach_frm`,
  `et_master_set_local_id/local_id`, `et_master_send/send_to/send_at/send_aggregated/send_zerocopy/send_batch/send_mailbox/send_fec_block`,
  `et_master_recv/set_tx_mode/stats`.
- **Esclavo:** `et_slave_create/open/close/destroy/mode/stats/send/send_at/send_to/recv`.

Estadísticas del maestro: `frames_tx/rx`, `bytes_tx/rx`, `dropped`, `backpressure`, `fec_blocks`,
`frame_errors`, `duplicates_tx`, `wkc_mismatches`, `sync_out_of_sync`, `mbx_retries`,
`local_id_dropped`.

### 5.5 Selección de protocolo (`protocols/protocol.h`)

```c
typedef enum { PROTOCOL_ETHERCAT = 0, PROTOCOL_ETHERTUX = 1 } protocol_t;
protocol_t  protocol_default(void);          /* ETHERCAT */
protocol_t  protocol_from_string(const char* name);
const char* protocol_name(protocol_t p);     /* "ethercat" / "ethertux" */
protocol_t  protocol_from_env(void);         /* lee PROTOCOL; default ETHERCAT */
```

La elección es **de configuración** (entorno/fichero/línea de comandos) y no cambia en runtime.
Ambos backends comparten la HAL de aceleración, pero tienen ciclos de vida independientes.

---

## 6. Integridad y aceleración

### 6.1 CRC

```c
uint32_t crc32(const void*, size_t);          /* CRC-32/Ethernet (zlib)      */
uint32_t crc32_raw(uint32_t seed, const void*, size_t);
uint32_t crc32c(const void*, size_t);         /* CRC-32C Castagnoli          */
uint32_t crc32c_raw(uint32_t seed, const void*, size_t);
```

Variantes explícitas por backend (`crc32_sw`, `crc32_sw16_raw`, `crc32_sw16_avx2`,
`crc32_sw16_neon`, equivalentes `crc32c_*`), selección en runtime
(`crc32_active_backend`, `crc32_small_backend`, `crc32_mid_backend`, `crc32_crossover`),
`crc32_selftest`/`crc32c_selftest` y `crc32_force_backend(name)` para diagnóstico.
El despacho elige por tamaño y por ISA **detectada**, nunca emite una instrucción no soportada.

### 6.2 GF(2⁸) y Reed-Solomon

`gf8_mul/gf8_inv` (tablas) y `rs_encode/rs_decode(k, n, ...)` sostienen la FEC de EtherTux.
`fec_active_backend()` informa del kernel en uso.

### 6.3 SIMD

`simd_memcpy`, `simd_batch_zero` y utilidades de `simd.h` con selección en runtime; base portable
y rutas AVX2/AVX-512/NEON/SVE aisladas por *target attribute*.

### 6.4 Detección y capacidades

`hwaccel_init()`, `hwaccel_selftest()`, `hw_caps()`, `hw_caps_for_interface(ifname, out)`,
`net_probe(ifname, net_caps_t*)` y `tx_timestamp_ns()`/`tx_hw_timestamp_ns(ifname,&ns)`/
`hwaccel_has_hw_timestamp(ifname)` para hardware timestamping de TX.

---

## 7. Memoria y concurrencia

### 7.1 Pools pre-asignados (`memory/mem.h`)

```c
mem_pool_create(pool_size, block_size);
mem_pool_create_ex(pool_size, block_size, hugepage, numa_local);
mem_pool_init/init_ex, mem_pool_alloc/free, mem_pool_prefault,
mem_pool_available/capacity, mem_pool_destroy/delete;
mem_lock_all(); mem_unlock_all(); mem_hugepage_size();
mem_current_numa_node(); mem_numa_nodes();
```

`mem_lock_all()` aplica `mlockall(MCL_CURRENT|MCL_FUTURE)`; `prefault` elimina *page faults* del
camino caliente. `alloc/free` son lock-free sobre free-list sin ABA.

### 7.2 Anillo SPSC (`concurrency/ring.h`)

`ring_t` de 4096 punteros con `head`/`tail` en líneas de caché separadas (sin contador
compartido, sin RMW atómico). `ring_push/pop`, variantes por lote `ring_push_batch/pop_batch`
(un solo *release* por lote), `ring_count/is_empty/is_full`. **WCET O(k) acotado**, sin heap.

### 7.3 MPMC acotada (`concurrency/mpmc.h`)

Algoritmo de Vyukov con celdas **embebidas** (`MPMC_CAPACITY=1024`, potencia de 2), sin nodos ni
ABA; `enqueue_pos`/`dequeue_pos` en líneas distintas. `mpmc_init/destroy` O(capacidad) solo en
arranque/parada; `mpmc_push/pop` O(1) amortizado.

### 7.4 Observabilidad interna (`concurrency/obs.h`)

`counters_t` (`published/consumed/dropped/errors/forwarded` atómicos), `trace_t` sobre
`trace_marker` de ftrace y autotest de colas (`selftest_ring`, `selftest_bounded_queue`) que
detecta pérdidas/duplicados.

---

## 8. Resiliencia y seguridad

| Mecanismo | API | Semántica |
| --- | --- | --- |
| Salud por adaptador | `tuxwarp_health_stats_t` (12 campos) | `last_success/failure/latency`, `consecutive_*`, `error_rate`, `cb_state`, `packet_*` |
| Circuit breaker | `TUXWARP_CB_CLOSED/OPEN/HALF_OPEN` | Se abre con fallos consecutivos y error rate alto |
| Failover | `tuxwarp_sirc_trigger_failover`, `prepare_failover`, `is_failover_ready` | *Warm standby* por índice de adaptador |
| Balanceo | 6 algoritmos (`ROUND_ROBIN`…`QPOLICY`) | `set_load_balance_algo` en runtime |
| Snapshot A/B | `snapshot_init/write/read/sequence/destroy` | Seqlock: lectura consistente sin bloqueo |
| WAL | `wal_open/append/sync/seq/close`, `wal_replay` | CRC por entrada, `fsync` por lotes, parada en la primera corrupta |
| Golden image | `golden_save/load/crc` | `tmp` + `fsync` + `rename` atómico |
| Watchdog SW/HW | `watchdog_*`, `watchdog_hw_*` | Heartbeat y reinicio por hardware |
| ESM (EtherTux) | `et_esm_*` | `INIT→CONFIG→SAFE→OP`, cuarentena `FAULT` |

La salud del adaptador se actualiza desde el driver con `tuxwarp_sirc_update_health_success/failure`
(mutex por adaptador); la ruta de datos no toma ese mutex.

---

## 9. Plataforma y persistencia

### 9.1 Abstracción de plataforma (`platform/tux_platform.h`)

Aísla diferencias Linux/Darwin: `cpu_set_t` portable, afinidad, reloj absoluto y banderas
ausentes. Es el primer include de `libtuxwarp.h`, de modo que todos los módulos lo ven antes de
`<sched.h>`.

### 9.2 Sonda de kernel (`hardware/kernel.h`)

```c
typedef struct { /* versión, RT, isolcpus, nohz_full, rcu_nocbs, ... */ } kernel_info_t;
status_t kernel_probe(kernel_info_t* info);
void     kernel_print(const kernel_info_t* info);
int      kernel_summary(const kernel_info_t* info, char* buf, size_t len);
bool     kernel_is_supported(const kernel_info_t* info);
```

### 9.3 IRQ, SMI y DRAM (`hardware/irq.h`)

`irq_table_init/destroy`, `irq_move_away_from_isolated`, `irq_set_affinity/get_affinity`,
`irq_table_print`; `smi_init/read/print` (System Management Interrupts); y
`dram_refresh_monitor_init/check` para caracterizar el jitter de refresco.

### 9.4 Energía (`hardware/power.h`)

`power_dma_latency_lock/unlock/current_ns` (PM QoS), `power_set_governor/get_governor`,
`power_disable_turbo`, `power_rt_throttling_active`, `power_max_safe_rt_threads(total, isolated)`.

### 9.5 Cliente del daemon `tuxrtd` (`platform/tuxrtd_client.h`)

Solicita al daemon la configuración de máximo rendimiento y la revierte:

```c
tuxwarp_tuxrtd_init(&h); tuxwarp_tuxrtd_available();
tuxwarp_tuxrtd_connect(&h, socket_path);
tuxwarp_tuxrtd_acquire(&h, profile, ...);   /* perfil de rendimiento */
tuxwarp_tuxrtd_max_performance(&h);         /* aislamiento, IRQ, governor, C-states, RT */
tuxwarp_tuxrtd_status/query/core_info(...);
tuxwarp_tuxrtd_restore_kernel(&h);          /* devuelve el kernel a su estado normal */
tuxwarp_tuxrtd_disconnect(&h);
```

### 9.6 Persistencia

- **AALID**: `et_aalid_save/load` conserva `{MAC → ID}` entre reinicios (escritura atómica).
- **Golden image**: `golden_save/load` para checkpoints de configuración.
- **WAL**: `wal_*` con reproducción verificada por CRC.

---

## 10. HAL de aceleración y hardware

| Área | API | Notas |
| --- | --- | --- |
| Dispatch de aceleración | `hwaccel_init/selftest/hw_caps/hw_caps_for_interface` | Congela la ISA disponible en la primera llamada |
| Capacidades de NIC | `net_probe(ifname, net_caps_t*)` | Detecta *offloads*, timestamping, colas, driver |
| CRC | `crc32*`/`crc32c*` | Software, AVX2, NEON, hardware |
| GF(2⁸)/RS | `gf8_mul/inv`, `rs_encode/decode` | Base de ET-FEC |
| Tiempo de TX | `tx_timestamp_ns`, `tx_hw_timestamp_ns`, `hwaccel_has_hw_timestamp` | Timestamping de hardware por NIC |
| Reloj rápido | `fastclock_*` | TSC / `CNTVCT_EL0` calibrado |

**Impacto en WCET:** la detección se ejecuta al abrir el puerto; el datapath solo consulta
punteros de función ya seleccionados.

---

## 11. Servicios de plataforma

- **Runtime core:** `init(handle, config)`, `tuxwarp_shutdown`, `event_publish`,
  `event_subscribe(event, timeout_us)`, `detect_platform`, `get_cycles`, `get_timestamp_ns`,
  `abi_version`, `abi_version_string`.
- **`config_t`:** CPUs habilitadas, `event_pool_size`, `batch_size`, `stack_size_kb`,
  `use_hugepages/numa_aware/simd/cpu_affinity`, `platform`, `lock_memory`,
  `use_hugepages_2mb`, `strict_isolation`, `use_deadline`, `use_bounded_mpmc`, `use_timerfd`,
  `rt_priority`, `deadline_runtime_ns`, `deadline_period_ns`, `cycle_period_ns`, `spin_guard_ns`.
- **Benchmark:** `benchmark_run(_ex)` con modos `LATENCY/THROUGHPUT/JITTER/STRESS/WCET/IRQ_SMI/AF_XDP/EVENTCOUNT`
  y `metrics_t` (min/max/avg/stddev, población, `wcet_ns`, `best_case_ns`,
  `p50/p99/p999/p9999`, `latency_spikes` frente a `LATENCY_TARGET_NS=10 µs`).
- **Puente de eventos:** `bridge_attach(bridge, handle, sink, user)`, `bridge_pump`,
  `bridge_detach`, `bridge_counters`; `tuxwarp_namespace_info()` describe el espacio de nombres.

---

## 12. Cómo consumir la biblioteca desde Mojo

Patrón real en `tuxrt` (`src/ffi/warp.mojo`):

```mojo
var lib = open_tuxwarp()                     # LIBTUXWARP_PATH o "libtuxwarp.so.0"
if not tuxwarp_available(lib):
    # la configuración se valida igualmente; el estado publica la carencia
var master = ec_master_create(lib)           # Optional[Pointer[...]]
if ec_master_open(lib, master, "enp2s0") != WARP_SUCCESS: ...
```

Reglas de oro (aprendidas en la integración):

1. **Handles opacos** → `Optional[Pointer[T, MutUntrackedOrigin]]`; se comprueban con `if not h:`.
   Mojo 1.2 no permite punteros nulos.
2. **Cadenas C** → `String.as_c_string_span()` sobre una copia local (`var local = name`) para
   que el buffer viva durante la llamada.
3. **Enums/`status_t`/`tuxwarp_err_t`** → `Int32`; nunca comparar un `-1` con `UInt32`.
4. **Buffers de salida** → punteros a campos de struct o parámetros (dirección estable).
5. **Carga perezosa**: `libtuxwarp` puede no estar instalada; el sondeo devuelve `False` y el
   sistema sigue. Un fallo de apertura de NIC devuelve `status_t` negativo, no aborta.

### Estado de los bindings FFI en `src/ffi`

| Área | Bindings existentes | Pendiente |
| --- | --- | --- |
| Red | `ethernet_interface_count/name/exists`, `net_usable`, `ethernet_link_speed_bps` | — |
| EtherCAT | `ec_master_create/open/open_redundant/set_timeout/scan/config_init/config_map/request_all_states/send_processdata/receive_processdata/iomap_size/slave_count/close/destroy` | SDO, DC, registros ESC |
| EtherTux | `et_master_create/open/open_ex/open_auto/set_local_id/send/send_to/recv/close/destroy`; `et_slave_*` | QoS, FEC, scheduler, topología |
| Adaptador unificado | **fábrica `tuxwarp_transport_adapter_*` + `tuxwarp_transport_vtable` (0.1.0)** | — |
| SIRC multi-NIC | — | `create_multi`, `send/recv_multi`, failover |

---

## 13. Build y pruebas

```bash
cmake -S libtuxwarp -B libtuxwarp/build -DCMAKE_BUILD_TYPE=Release
cmake --build libtuxwarp/build -j"$(nproc)"
ctest --test-dir libtuxwarp/build --output-on-failure
```

Suites (12, todas en verde): `test_core`, `test_lockfree`, `test_rt`, `test_resilience`,
`test_integration`, `test_network`, `test_hwaccel`, `test_ethertux`, `test_ethertux_v010`,
`test_aalid`, `test_multi_nic`, `test_tuxrtd`.

Opciones CMake: `BUILD_TESTS`, `BUILD_BENCHMARK`, `BUILD_TOOLS`, `BUILD_PROTOCOLS`, `USE_SIMD`,
`USE_HUGEPAGES`, `ENABLE_LTO`, `ENABLE_NATIVE` (no portable).
Dependencias: solo `Threads`, `libm`, `libdl`.
Instalación: `libtuxwarp.so*`, headers con estructura `include/`, `TuxWarpConfig.cmake`
(`find_package(TuxWarp)`), `libtuxwarp.pc`, `CPack` (TGZ/DEB/RPM) y `PKGBUILD` para Arch.
El SDK publicado en `sdk/` se sincroniza por arquitectura (`sdk/include/<arch>`,
`sdk/lib/<arch>`, `share/cmake/libtuxwarp.cmake`, `package.json`, `README.md`).

---

## 14. Limitaciones y trabajo pendiente (verificado)

1. **Solo buses Ethernet deterministas.** USB/UART/CAN/SPI/I2C/RS485 viven en `libtuxrt_core`;
   `tuxwarp_transport_vtable()` devuelve `NULL` para esos tipos (la fábrica responde `NOSYS`).
2. **`AF_PACKET` requiere `CAP_NET_RAW`**; sin permiso, `ec_master_open`/`et_master_open`
   devuelven `ERROR_IO`/`ERROR_INVALID`. DPDK/AF_XDP son opcionales y se cargan por `dlopen`.
3. **`et_header_build` y la longitud de cabecera**: el comentario del header dice 22 B mientras
   `et_pdu_build_header` devuelve 26 B (cabecera en el cable). Conviene unificar la documentación.
4. **`struct tuxwarp_sirc_t` está definido en el header** (no es opaco): los consumidores ven su
   representación interna. Para FFI conviene no pasarlo por valor ni replicarlo; usar la fábrica
   de adaptadores o funciones que lo tomen por puntero.
5. **Dos dominios de error** (`status_t` y `tuxwarp_err_t`) obligan a mapear en la frontera; no
   se convierten automáticamente.
6. **ABI sin códigos de resiliencia de alto nivel** (ECC/CRC de USS, `VERSION_MISMATCH`): esos
   códigos existen en `libtuxrt_core`; aquí `ERROR_CORRUPT` cubre la corrupción de integridad.
7. **Solo biblioteca compartida**: no se genera `.a`; el consumo es dinámico (dlopen o enlace).
8. **EtherCAT maestro**: cubre registro ESC, AL, PDO y CoE SDO por buzón; no implementa
   configuración de esclavas por ESI/EEPROM genérica (queda en la capa de aplicación).

---

## 15. Referencias

- API detallada: [`API.md`](API.md)
- Manual técnico: [`MANUAL_TECNICO.md`](MANUAL_TECNICO.md)
- Manual de framework: [`MANUAL_FRAMEWORK.md`](MANUAL_FRAMEWORK.md)
- Aceleración y HAL: [`ACELERACION_HARDWARE_HAL.md`](ACELERACION_HARDWARE_HAL.md)
- Protocolo EtherTux: [`no/Protocolo EtherTux.md`](no/Protocolo%20EtherTux.md)
- Benchmarking: [`BENCHMARKING.md`](BENCHMARKING.md)
- Enlace host↔MCU sobre `libtuxwarp` + `libtuxrt_core`:
  [`docs/architecture/ARQUITECTURA_PROTOCOLO_HOST_MCU.md`](../../docs/architecture/ARQUITECTURA_PROTOCOLO_HOST_MCU.md)
- ABI pública: `include/api/abi.h`, `include/libtuxwarp/libtuxwarp.h`, `include/api/transport.h`
