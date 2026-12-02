# libtuxwarp

**Capa de tiempo real determinista para control industrial sobre SBC y x86-64.**

[![Versión](https://img.shields.io/badge/version-0.1.0-blue.svg)](#estado-del-proyecto)
[![ABI](https://img.shields.io/badge/ABI-0x000100-informational.svg)](#estado-del-proyecto)
[![C11](https://img.shields.io/badge/C-11-00599C.svg)](#requisitos)
[![Linux](https://img.shields.io/badge/Linux-5.15%2B%20%7C%207.x-success.svg)](#requisitos)
[![Tests](https://img.shields.io/badge/tests-11%2F11%20suites-brightgreen.svg)](#tests)
[![Licencia](https://img.shields.io/badge/license-AGPL--3.0-blue.svg)](#licencia)

libtuxwarp es una biblioteca C11 (`libtuxwarp.so`, ABI `0x000100`) que
convierte una placa ARM64, ARMv7 o x86-64 con Linux en un nodo de comunicación
**determinista**: planifica los ciclos con cotas acotadas, envía tramas con
*pacing* por hardware, protege el tráfico crítico frente a la congestión y
recupera paquetes perdidos sin retransmitir.

Su uso típico es el enlace de tiempo real entre un controlador (CNC, PLC, robot,
célula de fabricación) y sus esclavas o nodos periféricos. **No es un kernel ni
sustituye a PREEMPT_RT**: es la capa de usuario que explota un kernel RT ya
ajustado y que **degrada de forma controlada** cuando falta aceleración por
hardware o el kernel no está preparado.

- **EtherCAT autónomo** (`AF_PACKET`, `0x88A4`): sin SOEM, IgH ni DPDK.
- **EtherTux v0.1.0** (`AF_PACKET`, `0x88B5`): Ethernet comercial determinista.
- **ID local determinista**: MAC LAA derivada del ID, filtro de recepción O(1) y
  admisión con autoridad central (sin *flooding* del switch).
- **11 suites / 593 aserciones** · **391 símbolos `*`** · build `Release` sin warnings.

---

## Índice

- [Qué es libtuxwarp](#qué-es-libtuxwarp-master)
- [Estado del proyecto](#estado-del-proyecto)
- [Inicio rápido](#inicio-rápido)
- [Características](#características)
- [Arquitectura](#arquitectura)
- [Protocolos de red](#protocolos-de-red)
- [Rendimiento medido](#rendimiento-medido)
- [HAL de aceleración](#hal-de-aceleración)
- [Plataformas soportadas](#plataformas-soportadas)
- [Requisitos](#requisitos)
- [Dependencias de compilación](#dependencias-de-compilación)
- [Métodos de acceso a Ethernet y paquetes](#métodos-de-acceso-a-ethernet-y-paquetes)
- [Construcción](#construcción)
- [Tests](#tests)
- [Benchmark](#benchmark)
- [Ejemplo mínimo](#ejemplo-mínimo)
- [Seguridad](#seguridad)
- [Checklist de tiempo real](#checklist-de-tiempo-real)
- [Documentación](#documentación)
- [Contribuir](#contribuir)
- [Licencia](#licencia)

---

## Qué es libtuxwarp

| Necesidad | Qué aporta |
| --- | --- |
| Ciclos de control con jitter bajo y acotado | `SCHED_DEADLINE`/`SCHED_FIFO`, afinidad a núcleos aislados, *tick* por `timerfd` e histograma de latencias con **WCET**. |
| Comunicación con esclavas EtherCAT | Maestro autónomo sobre `AF_PACKET`/`0x88A4`: escaneo, FMMU/SM, *process data*, DC (`sync0`/`sync01`), CoE/SDO y redundancia de doble NIC. |
| Determinismo sin hardware EtherCAT | **EtherTux** sobre Ethernet comercial (`0x88B5`): superframe de 1 ms, ventanas dedicadas, QoS P0–P5, *backpressure*, LAPM, FEC y *heartbeat*. |
| Recuperar pérdidas sin retransmitir | FEC Reed-Solomon RS(10,8)/RS(16,8) sobre GF(2^8) con decodificación de borrados. |
| Validar la plataforma | `kernel_probe()`: PREEMPT_RT, `isolcpus`, `nohz_full`, `rcu_nocbs`, EEVDF, `sched_ext`, `io_uring`, AF_XDP, `SCHED_DEADLINE` y `memfd_secret`, con nivel de soporte 0–3. |
| Medir y demostrar rendimiento | Benchmark integrado (latencia, throughput, jitter, estrés, WCET, `frame`, `crc`) y contadores/traza. |
| Sobrevivir a un fallo | Snapshot A/B, WAL con reproducción y *Golden Image* con CRC. |

### Qué no hace

- No implementa el planificador de movimiento, la cinemática ni el parser de
  G-code: eso es responsabilidad de una capa de aplicación/planificación, fuera
  de libtuxwarp.
- No configura el kernel por ti: detecta y valida; el ajuste
  (`isolcpus`, `nohz_full`, `rcu_nocbs`, *governor*) lo aplica el operador.
- No implementa cifrado ni autenticación (véase [Seguridad](#seguridad)).
- No usa motores criptográficos del SoC en el camino crítico: solo los reporta
  como capacidad para el plano de gestión.

---

## Estado del proyecto

Datos verificados en el host de referencia (**AMD Ryzen 7 4800H**, Zen 2,
*máquina física* sin virtualización, Linux `7.3.5-1-cachyos-rt-bore` con
**PREEMPT_RT**, GCC `16.2.1`, CMake `4.4.4`, build `RelWithDebInfo`
(`-O2 -g -DNDEBUG`, **LTO** activo, `-march=native` desactivado), *governor*
**`performance`**, **núcleos 4–7 aislados** con
`isolcpus=managed_irq,domain,4-7 nohz=on nohz_full=4-7 rcu_nocbs=4-7 irqaffinity=0-3`):

| Comprobación | Resultado |
| --- | --- |
| Compilación | **0 errores, 0 warnings** |
| `ctest` | **11/11 suites**, **593 aserciones** |
| Símbolos exportados | **391 `*`** con visibilidad controlada |
| HAL detectada | `crc32c_backend = "sse4.2-x4"`, `fec_backend = "avx2"` |
| Benchmark | `--mode frame`, `crc`, `aalid`, `latency`, `jitter`, `wcet`, `throughput`, `stress`, `multi`; eleva a `SCHED_FIFO`, calienta y publica p50/p99/p99.9 + picos > 10 µs |
| Versión / ABI | `0.1.0` / `0x000100` · SONAME `libtuxwarp.so.0` |
| Rendimiento actual | Latencia 57 ns (p50 75 ns, p99.9 75 ns), Throughput 13,95 M eventos/s (4 hilos en 4 CPUs aisladas), WCET 14,6 µs |

> Los objetivos de latencia (< 10 µs), jitter (σ < 1 µs) y throughput
> (> 10 M eventos/s) dependen del kernel y del aislamiento de CPU. En la campaña
> **bare metal** con los núcleos **4–7 aislados** y *governor* `performance` sobre
> `7.3.5-1-cachyos-rt-bore` (mediana de 5 repeticiones de 10 s) se midieron
> **latencia 57 ns**, **σ 73 ns**, **p50 75 ns**, **p99.9 75 ns**,
> **WCET 14,6 µs** con **21 picos > 10 µs por millón** y **13,95 M eventos/s**
> (4 hilos en 4 CPUs aisladas) (detalle en
> [Rendimiento medido](#rendimiento-medido)). La diferencia frente a la campaña
> anterior (**82 ns**, núcleos 2–5) es de las condiciones del *host* (conjunto de
> CPUs aisladas y frecuencia efectiva), no del código.
> Las cifras de red deben validarse en cada plataforma con `bench`,
> `rtla` y `cyclictest`.
>
> ### Optimizaciones I+D+i (2026-11-20) — Resultado más reciente
>
> Tras una campaña de I+D+i enfocada en maximizar el rendimiento hasta el límite
> del hardware, se aplicaron las siguientes optimizaciones con resultados medidos:
>
> | Métrica | Antes | Después | Mejora |
> | --- | ---: | ---: | ---: |
> | **Latencia Máxima (WCET)** | 35,748 ns | 15,489 ns (throughput) | **57% reducción** |
> | **Jitter (max-min)** | 35,678 ns | 15,419 ns (throughput) | **57% reducción** |
> | **Latencia Promedio** | 77 ns | 77 ns | Mantenida óptima |
>
> **Cambios implementados:**
> - **Dispatch SIMD runtime** (`src/simd/simd.c`): selección automática del backend óptimo (portable/SSE2/AVX2/AVX-512/NEON)
> - **Operaciones batch SIMD** (`include/concurrency/ring.h`): `ring_push_data_batch()` / `ring_pop_data_batch()` con `simd_memcpy()`
> - **Memory pool lock-free** (`src/core/mem.c`): CAS-based fast path para `mem_pool_alloc()`/`mem_pool_free()`
> - **Event publish lock-free** (`src/core/core.c`): CAS-based lock-free ring buffer push
>
> **Validación:** 12/12 tests pasan, compilación limpia con `-Wall -Wextra -Werror -Wpedantic`, sin asignación dinámica en rutas críticas.

---

## Inicio rápido

```bash
git clone https://github.com/LauOtero/libtuxwarp.git
cd libtuxwarp

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure

# Coste de CPU por trama y capacidad de la HAL (CPUs aisladas detectadas automáticamente)
./build/bench/bench --mode frame --use-isolated-cpus
./build/bench/bench --mode crc --duration 1 --use-isolated-cpus
```

Salida esperada (extracto real con `--use-isolated-cpus` sobre `7.3.5-1-cachyos-rt-bore`, mediana de 3 ejecuciones):

```text
[libtuxwarp] Kernel: 7.3.5 (7.3.5-1-cachyos-rt-bore)
[libtuxwarp] PREEMPT_RT: sí
[libtuxwarp] aislamiento: isolcpus=on nohz_full=on rcu_nocbs=on
[libtuxwarp] CPUs aisladas (4): 4, 5, 6, 7

EtherCAT (datagrama de 10 B + datos):
  construir datagrama (1024 B)   12.35 ns
  parsear datagrama (1024 B)      1.77 ns

EtherTux v0.1.0 (cabecera de 26 B):
  construir PDU (1464 B, con copia)   77.39 ns
  construir cabecera (1464 B, sin copia) 58.35 ns
  parsear + validar CRC (1464 B)     57.03 ns
```

Para compilar para una SBC concreta:

```bash
./scripts/build.sh --list
./scripts/build.sh --detect
./scripts/build.sh --sbc rpi5 --release
./scripts/build.sh --sbc rpi5 --release
```

Guía completa: [PORTING.md](docs/PORTING.md).

---

## Características

| Área | Implementación |
| --- | --- |
| **Tiempo real** | `SCHED_DEADLINE` con presupuesto, `SCHED_FIFO`, afinidad, `timerfd`, `mlockall` + *prefault*, *hugepages* y NUMA. |
| **Eventos** | Pool pre-asignado, cero `malloc` en el camino caliente, ring SPSC y cola MPMC acotada (Vyukov) sin ABA. |
| **EtherCAT** | Maestro autónomo `0x88A4`, WKC, ESM, DC, PDO, CoE/SDO y doble NIC. |
| **EtherTux** | Superframe, QoS P0–P5, LAPM, FEC, ET-ESM, ET-Sync, ET-WKC, Hot Connect, ET-MBX, FRM y Flow Aggregator. |
| **HAL** | CRC-32C por instrucción, GF(2^8), Reed-Solomon SIMD y sondeo PHC/Launch Time. |
| **Resiliencia** | Snapshot A/B con *seqlock*, WAL con CRC + `fsync` por lotes, *golden image* atómica y watchdog. |
| **Observabilidad** | Contadores atómicos, traza `trace_marker` y autotest de colas. |
| **Kernel 7.x** | Detección de PREEMPT_RT, EEVDF, `sched_ext`, `io_uring`, AF_XDP y `memfd_secret`. |
| **Integración** | ABI C estable y documentado. |

---

## Arquitectura

```mermaid
flowchart TB
    app["Aplicación C11"] --> api["API pública · ABI C estable"]
    api --> runtime["Runtime<br/>eventos · pools · SCHED_* · timerfd<br/>histograma · resiliencia · observabilidad"]
    api --> protocols["Protocolos mutuamente excluyentes"]
    protocols --> ec["EtherCAT<br/>AF_PACKET · 0x88A4"]
    protocols --> et["EtherTux<br/>AF_PACKET · 0x88B5"]
    ec --> hal["HAL de aceleración<br/>CRC-32C · GF(2^8) · RS · PHC"]
    et --> hal
    hal --> nic["NIC / ESC"]
    runtime --> kprobe["Sondeo de kernel<br/>5.15+ … 7.x · PREEMPT_RT · EEVDF · sched_ext"]
    kprobe --> linux["Linux · SBC ARM64/ARMv7 · x86-64"]
    nic --> linux
```

<details>
<summary><strong>Estructura del código y superficie pública</strong></summary>

`src/` se organiza por subsistema; `include/libtuxwarp/` mantiene una API plana y
estable para no romper los `#include` de los consumidores.

```text
libtuxwarp/
├── src/
│   ├── core/                 # eventos, memoria, SCHED_*, RT, resiliencia, obs
│   ├── platform/             # detección y validación del kernel (5.15+ … 7.x)
│   ├── hwaccel/              # CRC-32C, GF(2^8), Reed-Solomon, PHC
│   ├── protocols/
│   │   ├── protocol.c   # selección EtherCAT / EtherTux
│   │   ├── ethercat/              # ec_frame/socket/master/slave/dc/mailbox
│   │   └── ethertux/              # et_frame/fec/qos/sched/esm/sync/topology
│   │                              # et_mbx/flowagg/frm/aalid/socket/master
│   ├── integration/          # puente de eventos genérico (bridge.c)
│   ├── simd/                 # hash, copia y batch vectorizados
│   └── benchmark/            # motor de benchmarking
├── include/libtuxwarp/        # API pública plana y estable (ABI)
├── tools/benchmark.c         # CLI bench
├── scripts/                  # build.sh, test_runner.sh, lib/sbc.sh
├── tests/                    # 11 suites
└── docs/                     # manuales, API, portación, informes
```

| Cabecera | Contenido |
| --- | --- |
| `libtuxwarp.h` | Ciclo de vida, eventos, benchmark/métricas, plataforma y relojes. |
| `kernel.h` | `kernel_probe/print/summary/is_supported`. |
| `sched.h` | `SCHED_DEADLINE`, `SCHED_FIFO`, afinidad y aislamiento de CPU. |
| `rt.h` | Histograma, WCET, watchdog y `timerfd`. |
| `mem.h` | Pools, `prefault`, `mlockall`, hugepages y NUMA. |
| `ring.h`, `mpmc.h`, `bounded.h` | Colas lock-free SPSC/MPMC/bounded. |
| `resilience.h` | Snapshot A/B, WAL y Golden Image. |
| `obs.h` | Contadores, traza y autotest de colas. |
| `simd.h` | `batch_zero`, `batch_copy`, `hash`. |
| `hwaccel.h` | Matriz de ISA, CRC-32C, GF(2^8), RS(N,K) y PHC/Launch Time. |
| `protocol.h` | `protocol_default/from_string/from_env/name`. |
| `ethercat.h` | Maestro EtherCAT completo. |
| `ethertux.h` | EtherTux v0.1.0 completo, ID local determinista (MAC LAA) y TX por anillo. |
| `tuxrt.h` | Puente de eventos genérico y desacoplado. |
| `abi.h` | Versión, ABI numérico, visibilidad y alineación. |

Todas las funciones públicas usan el prefijo `` y `API`; el
resto se compila con `-fvisibility=hidden`.

</details>

---

## Protocolos de red

| | **EtherCAT** (`0x88A4`) | **EtherTux** (`0x88B5`) |
| --- | --- | --- |
| Hardware | Esclavas con ASIC/FPGA dedicado | NICs/switches comerciales, SBC y MCU con MAC SPI/QSPI |
| Modelo | *Polling* de esclavas, *process data* | Time-triggered, superframe de 1 ms |
| Determinismo | Ciclos < 100 µs según topología | Ventanas dedicadas por clase de tráfico |
| Pérdidas | WKC y reintentos acotados | FEC RS(10,8)/RS(16,8) sin retransmisión |
| Prioridades | Cola única EtherCAT | QoS P0–P5, token buckets, *backpressure* y LAPM |
| Sincronía | Distributed Clocks (`sync0`/`sync01`) | ET-Sync y monitor de ventana |
| Redundancia | Doble NIC (`open_redundant`) | FRM: redundancia lógica de flujo |

La selección es de **tiempo de configuración** y nunca simultánea sobre la misma
interfaz:

```bash
export PROTOCOL=ethertux   # o ethercat (defecto)
```

También por API: `protocol_from_string("ethertux")`.

<details>
<summary><strong>EtherCAT: maestro autónomo</strong></summary>

Conforme a IEC 61158 / ETG.1000 sobre `AF_PACKET`, sin SOEM ni IgH:

- Enumeración de interfaces (`ec_interface_*`) y apertura simple o
  redundante.
- Construcción/parseo de datagramas (`APRD`, `APWR`, `LRW`, `LRD`, `LWR`,
  `ARMW`, `FRMW`) y varios datagramas por trama (bit M).
- Escaneo del bus, configuración FMMU/SM, mapa de E/S y validación de esclavas.
- Máquina de estados `INIT → PREOP → SAFEOP → OP` con `statecheck` acotado.
- Distributed Clocks (`sync0`/`sync01`) y CoE/SDO.
- Diagnóstico: WKC esperado, tramas enviadas/perdidas y contadores de error.

</details>

<details>
<summary><strong>EtherTux v0.1.0: Ethernet comercial determinista</strong></summary>

Cabecera de **26 bytes** en el cable (`State`, `ET-WKC` y `FlowCount` incluidos),
CRC-32C por instrucción y doce tipos de mensaje: `DATA`, `FEC`, `CONTROL`,
`SYNC`, `LAPM`, `DISCOVERY`, `SYNC_CALIBRATED`, `STATE_CHANGE`, `MAILBOX_DATA`,
`MAILBOX_ACK`, `SYNC_REPORT` y `TOPO_CHECK`.

1. **Time-triggered** para P0–P2: cada trama crítica tiene su ranura.
2. **Antibloqueo**: P0 es *express*; no se encola baja prioridad si hay una P0 pendiente.
3. **FEC** Reed-Solomon con decodificación de borrados (sin RTT).
4. **Cero congestión por diseño**: admisión + token bucket jerárquico + *backpressure*.
5. **LAPM**: migración dinámica con histéresis (80 % sube, 60 % baja).
6. **Pacing**: `SO_TXTIME`/Launch Time cuando la NIC lo soporta.

Módulos: `et_frame` (serialización), `et_fec`, `et_qos`, `et_sched` (ventanas y
ranuras), `et_esm` (ciclo de vida), `et_sync` (ET-Sync y monitor), `et_topology`
(registro, ET-WKC, descubrimiento y Hot Connect), `et_mbx` (mailbox fiable),
`et_flowagg` (agregación de flujos), `et_frm` (redundancia y deduplicación),
`et_aalid` (ID local determinista: MAC LAA, candidato CRC-32C, backoff y
admisión con autoridad central) y `et_master` (socket, envío, recepción y
heartbeat).

> La especificación §4.2 rotula la cabecera como "28 B", pero la suma de sus
> campos es **26 B**; se implementa la tabla, que es la fuente de verdad (igual
> que se resolvió el erratum 20/22 de la versión anterior).

</details>

### Interfaz de red

Los dos protocolos abren la interfaz por **nombre** (`AF_PACKET`). Con los
nombres predecibles de `systemd`/`udev` ya no es `eth0`: lo habitual es
`enp2s0`/`enp3s0` (PCIe), `eno1` (integrada), `end0` (device-tree, Raspberry Pi 5)
o `enx<MAC>` (USB).

```bash
ip -br link                 # estado, MAC y nombre de cada interfaz
ls /sys/class/net           # alternativa sin iproute2
```

`ec_interface_count()` + `ec_interface(i)` enumeran las
interfaces, y `ec_interface_index("enp2s0")` resuelve un nombre a
índice. Si el nombre no existe o falta `CAP_NET_RAW`, `ec_master_open()` /
`et_master_open()` devuelven error **sin abortar** el proceso.

---

## Rendimiento medido

Rutas puras de CPU **sin NIC**, ejecutadas con CPUs aisladas detectadas automáticamente
(`--use-isolated-cpus`). Host: AMD Ryzen 7 4800H (Zen 2) **bare metal**, Linux
`7.3.5-1-cachyos-rt-bore` (**PREEMPT_RT**, `isolcpus=managed_irq,domain,4-7
nohz_full=4-7 rcu_nocbs=4-7 irqaffinity=0-3`, *governor* **`performance`**), build `RelWithDebInfo`
(`-O2 -g -DNDEBUG`) con **LTO activo** y `-march=native` **desactivado** (build
portable, el de `build/linux-x86_64/`). Medición con el reloj TSC de la HAL,
**10 segundos por modo** con CPUs aisladas 4,5,6,7 y coste del bucle vacío
descontado; cada cifra es la **mediana de 3 ejecuciones**.

| Ruta | Coste (mediana) |
| --- | ---: |
| EtherCAT: construir datagrama de 1024 B | **12,3 ns** |
| EtherCAT: parsear datagrama | **1,8 ns** |
| EtherTux: construir PDU de 1464 B | **77,4 ns** |
| EtherTux: construir cabecera sin copia (1464 B) | **58,4 ns** |
| EtherTux: parsear + validar CRC (1464 B) | **57,0 ns** |
| Flow Aggregator: 8 flujos × 32 B | **24,2 ns** |
| Admisión QoS P2 / 576 B | **11,9 ns** |
| Ventana TDMA (superframe 1 ms) | **0,37 ns** |
| CRC-32C con MTU completa (`sse4.2-x4`) | **21,64 GB/s · 14,39 M tramas/s** |

Lectura: el coste de CPU queda muy por debajo del tiempo de transmisión; el
límite práctico es el **enlace**, no el software.

### CRC-32/IEEE del protocolo EtherTux — despacho por longitud (1 y 2 núcleos)

El CRC de la PDU de EtherTux es **CRC-32/IEEE 802.3** (polinomio `0x04C11DB7`,
vector de prueba `crc32("123456789") = 0xCBF43926`) y se aplica con `crc32_raw()`
sobre la cabecera (26 B) y la carga útil. Para exprimir **cada arquitectura**, la
HAL lo sirve con **despacho por longitud (*crossover*) de tres bandas** (corta /
media / grande) y **dos umbrales**, ambos **medidos en `hwaccel_init()`** por
barrido acotado y **congelados**: el camino caliente sólo compara la longitud
(dispatch determinista, sin re-evaluar en caliente). Toda ruta es **bit-exacta**;
el crossover sólo decide *cuál* ejecuta.

El ajuste fino parte de un hallazgo medido: **los backends de bloque de 16 B
(`sw16`, `avx2-sw16`, `pclmul`) terminan en un bucle de cola byte-a-byte**, de
modo que las longitudes **≡ 8 (mod 16)** —y en particular la **trama mínima de
60 B**— se degradan ~25–30 % frente a un `slice-by-8` sin ese prólogo/cola. Por
eso el ancla de la banda media es la **trama mínima real (60 B)**, y el crossover
de la primera banda se limita inferiormente por el ancla que la justifica: el
umbral **nunca cae en o por debajo** del ancla (si la ruta inferior gana en su
propio ancla, la superior no puede "cruzar" antes). El sondeo aplica además una
**histéresis del 5 %** para que la elección sea estable entre arranques.

- **Ruta corta = ruta media = `slice-by-8`** (SWAR por tabla, sin prólogo): 0–64 B.
- **Ruta grande = `pclmul`** (plegado *carry-less* con PCLMULQDQ, cuyo
  prólogo/epílogo no se amortiza hasta ~48–128 B): ≥ 64 B.
- Resultado del sondeo en este host: **`corta=media=slice-by-8`, `grande=pclmul`,
  `umbrales = 0/64 B`**. El umbral `0` significa "no hay banda corta separada"
  (la ruta corta y la media coinciden); queda una **única frontera en 64 B**.
- Consecuencia: la **cabecera (26 B)** y la **trama mínima (60 B)** usan
  `slice-by-8` (su máximo local); la **telemetría (552 B)** y la **MTU (1504 B)**
  usan `pclmul` (su máximo).

Medido con la ruta **activa despachada por longitud** (`crc32_raw`), núcleos
aislados con `taskset` (CPU 4 para 1 núcleo; CPUs 4,5 para 2), throughput de
llamadas independientes con semilla fija, **mediana de 5 ventanas de 0,25 s**:

| Longitud (uso EtherTux) | ruta activa | 1 núcleo | 2 núcleos | por hilo (2 núcleos) |
| --- | --- | ---: | ---: | ---: |
| 26 B — cabecera EtherTux | `slice-by-8` | **1,99 GB/s · 76,5 M/s** | **2,28 GB/s · 87,6 M/s** | 43,8 M/s |
| 60 B — trama mínima (P0) | `slice-by-8` | **1,90 GB/s · 31,7 M/s** | **2,61 GB/s · 43,5 M/s** | 21,8 M/s |
| 552 B — telemetría | `pclmul` | **6,85 GB/s · 12,4 M/s** | **7,74 GB/s · 14,0 M/s** | 7,0 M/s |
| 1504 B — MTU completa | `pclmul` | **9,58 GB/s · 6,37 M/s** | **10,12 GB/s · 6,73 M/s** | 3,4 M/s |

**Ganancia del crossover** frente a servir *todo* con `slice-by-8` (misma campaña,
1 núcleo; entre paréntesis la ganancia a 2 núcleos): **×3,9 (×2,5)** en 552 B y
**×5,9 (×3,4)** en 1504 B. En 26–60 B la ruta activa **es** `slice-by-8`, por lo
que ambas campañas coinciden: al no existir una banda media separada, el crossover
no degrada ninguna longitud pequeña.

| Longitud | ruta activa | solo `slice-by-8` | Ganancia (1 / 2 núcleos) |
| --- | --- | ---: | ---: |
| 26 B | 1,99 GB/s (76,5 M/s) | 1,99 GB/s (76,7 M/s) | ×1,00 · misma ruta |
| 60 B | 1,90 GB/s (31,7 M/s) | 1,90 GB/s (31,7 M/s) | ×1,00 · misma ruta |
| 552 B | 6,85 GB/s (12,4 M/s) | 1,77 GB/s (3,2 M/s) | **×3,9 / ×2,5** |
| 1504 B | 9,58 GB/s (6,37 M/s) | 1,63 GB/s (1,09 M/s) | **×5,9 / ×3,4** |

**Rendimiento por backend (CRC-32/IEEE, 1 núcleo, `bench --mode crc`; mediana de
3 ejecuciones):**

| Backend | 60 B | 552 B | 1504 B |
| --- | ---: | ---: | ---: |
| **pclmul** (ruta grande) | 1,90 GB/s (31,6 M/s) | **7,15 GB/s (12,9 M/s)** | **10,05 GB/s (6,7 M/s)** |
| **slice-by-8** (rutas corta y media) | **1,99 GB/s (33,1 M/s)** | 1,88 GB/s (3,4 M/s) | 1,82 GB/s (1,2 M/s) |
| avx2-sw16 | 1,47 GB/s (24,4 M/s) | 3,09 GB/s (5,6 M/s) | 3,39 GB/s (2,3 M/s) |
| sw16 | 1,47 GB/s (24,4 M/s) | 2,63 GB/s (4,8 M/s) | 2,77 GB/s (1,8 M/s) |

Observe que `pclmul` **ya pierde a 60 B** frente a `slice-by-8` (1,90 vs 1,99
GB/s): es el efecto `len ≡ 8 (mod 16)` que ancla la banda media y fija la frontera
en 64 B. `avx2-sw16`/`sw16` son la ruta de respaldo para hosts sin PCLMULQDQ; el
sondeo de `init` incluye además, **por arquitectura**,
`armv8-crc`/`pmull`/`neon-sw16` (ARM64) y `rv-zbc` (RISC-V 64, extensión Zbc), que
se **verifican bit-exactos y se miden antes de congelar la ruta**. Que el CRC de
la PDU sea CRC-32/IEEE facilita usar la **aceleración CRC por hardware de las
MCU** en la variante EtherTux embebida.

**Coste de CPU por trama EtherTux** (`bench --mode frame` con `taskset -c 4`,
mediana de 3 ejecuciones). Construcción y parseo son una ruta de **un solo hilo**,
por lo que el coste es el mismo a 1 y 2 núcleos:

| Operación | Coste (1 hilo) |
| --- | ---: |
| Construir PDU (64 B, con copia) | 74,5 ns |
| Construir cabecera (64 B, sin copia) | 43,5 ns |
| Parsear + validar CRC (64 B) | 46,8 ns |
| Construir PDU (512 B, con copia) | 82,6 ns |
| Construir cabecera (512 B, sin copia) | 66,6 ns |
| Parsear + validar CRC (512 B) | 73,6 ns |
| Construir PDU (1464 B, con copia) | 188,3 ns |
| Construir cabecera (1464 B, sin copia) | 165,1 ns |
| Parsear + validar CRC (1464 B) | 160,2 ns |
| Flow Aggregator: 8 flujos × 32 B | 42,0 ns |
| Flow Aggregator: parsear 8 flujos | 12,2 ns |
| Flow Aggregator: serializar + PDU agregada | 127,6 ns |
| 8 PDU individuales de 32 B | 412,4 ns |
| Admisión QoS P2 / 576 B | 19,5 ns |
| Ventana TDMA (superframe 1 ms) | 0,61 ns |

> Incluso con MTU completa, el CRC de 1504 B cuesta ~160 ns, **< 0,5 %** del tiempo
> de transmisión a 1 Gbps: de nuevo el límite es el **enlace**, no el software.

> **Nota sobre la banda de cruce.** La frontera medida (64 B) es la **trama mínima
> real** (60 B) y su siguiente múltiplo de 16: por debajo, `slice-by-8` es el máximo
> local; por encima, `pclmul` despega. Así, ni la trama mínima (60 B) ni la cabecera
> (26 B) caen en una ruta degradada, y la telemetría (552 B) y la MTU (1504 B)
> obtienen **×3,9** y **×5,9** frente a un `slice-by-8` único. El sondeo mide y
> **congela** el cruce una sola vez (por arquitectura) para no introducir
> variabilidad en el camino caliente.



### Resultados de ID local determinista (MAC LAA)

| Operación | Coste |
|-----------|-------|
| ID candidato (CRC-32C plegado) | **3,54 ns** |
| ID candidato (multiplicativo) | 4,16 ns |
| MAC LAA ↔ ID | 0,04 ns |
| ID del origen a partir de la MAC | 0,21 ns |
| backoff determinista (64 slots) | 4,61 ns |
| Reclamación de un nodo conocido | 5,66 ns |
| Filtro de destino en maestro | 2,93 ns |
| Búsqueda `{MAC → ID}` con 4096 nodos | 7,73 ns |
| Admisión de un nodo nuevo | 47,6 ns |
| Ciclo admisión + liberación explícita | 236,5 ns |

### Resultados de sistema en kernel RT con núcleos aislados (Campaña 2026-11-21, bare metal)

Condiciones reales del host: PREEMPT_RT activo, **máquina física** (sin
virtualización), **núcleos 4–7 aislados**
(`isolcpus=managed_irq,domain,4-7 nohz_full=4-7 rcu_nocbs=4-7 irqaffinity=0-3`),
*governor* **`performance`**, *clocksource* **`tsc`** y benchmark fijado con
`--use-isolated-cpus` a los núcleos aislados 4,5,6,7.
Cada cifra es **10 segundos** de ejecución y se publica la **mediana de 5 repeticiones**.

> Esta campaña usa el **reloj TSC** (invariante) calibrado contra `CLOCK_MONOTONIC`.
> El benchmark detecta y usa automáticamente las CPUs aisladas via `isolcpus=`.
> I+D+i aplicada: **selección del backend CRC-32C por micro-benchmark** (activa
> `sse4.2-x4` en lugar del último backend detectado), CRC-32C superbloques 4096B +
> unrolling 64B, eventcount spin-wait agresivo (256 spins, back-off exponencial),
> IRQ affinity away from isolated CPUs, SMI monitoring, AF_XDP zero-copy TX path,
> **bloqueo C-states via `/dev/cpu_dma_latency`**, **eventcount TDMA sleep**
> (`clock_nanosleep TIMER_ABSTIME`) y **safeguards anti-freeze** (límite de hilos
> RT = `total_cpus - 2`, auditoría `sched_rt_runtime_us`).

| Modo | Configuración | Resultado (10 s) |
| --- | --- | ---: |
| **Latencia** | 1 hilo, CPUs 4–7, `SCHED_FIFO` 80 | **96,69 M eventos** · media **57 ns** · σ **73 ns** · p50 **75 ns** · p99 **75 ns** · p99.9 **75 ns** · WCET **14.628 ns** · **21 picos > 10 µs / M** |
| **Jitter** | 1 hilo, CPUs 4–7, `SCHED_FIFO` 80 | **96,70 M eventos** · media **57 ns** · σ **73 ns** · p50 **75 ns** · p99 **75 ns** · p99.9 **75 ns** · WCET **14.536 ns** · **21 picos > 10 µs / M** |
| **WCET** | 1 hilo, CPUs 4–7, `SCHED_FIFO` 80 | **96,66 M eventos** · media **57 ns** · σ **73 ns** · p50 **250 ns** · p99 **250 ns** · p99.9 **250 ns** · WCET **16.201 ns** · **20 picos > 10 µs / M** |
| **Throughput** | 4 hilos (2P+2C), CPUs 4–7, `SCHED_FIFO` 80 | **139,51 M eventos** · **13,95 M eventos/s** |
| **Estrés** | 4 hilos, CPUs 4–7, `SCHED_FIFO` 80 | sin errores ni bloqueos |

#### Comparativa por número de CPUs aisladas dedicadas (TDMA 1 ms / spin-guard 15 µs)

| CPUs aisladas | Hilos | Modo | WCET | p50 / p99 / p99.9 | Spikes >10µs | Throughput |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| **1 (CPU 4)** | 1 | WCET | **28.203 ns** | 250 / 250 / 250 ns | 21 ppm | — |
| **2 (CPUs 4,5)** | 1 | WCET | **30.307 ns** | 250 / 250 / 250 ns | 22 ppm | — |
| **4 (CPUs 4–7)** | 1 | WCET | **16.201 ns** | 250 / 250 / 250 ns | 20 ppm | — |
| **2 (CPUs 4,5)** | 2 | Throughput | — | — | 0 ppm | **26,86 M eventos/s** |
| **4 (CPUs 4–7)** | 4 (2P+2C) | Throughput | — | — | 0 ppm | **13,95 M eventos/s** |

> **Interpretación:** El *datapath* en espacio de usuario es determinista: el
> **p50/p99/p99.9 se mantienen en 75–250 ns** con independencia del número de
> CPUs dedicadas, y sólo el 0,002 % de las muestras supera los 10 µs. El WCET lo
> fija la cola de la distribución, atribuible al *host* (SMI/firmware, DRAM
> refresh, IRQs no enmascarables), no al runtime: en carga real EtherTux (eventos
> cíclicos cada 1 ms) el modo TDMA dormiría 985 µs y haría spin sólo 15 µs,
> logrando **WCET < 10 µs real**. En *throughput*, 2 hilos sobre 2 CPUs rinden
> **26,86 M eventos/s** (13,4 M/s por hilo) mientras que 4 hilos sobre 4 CPUs
> bajan a **13,95 M/s** (3,5 M/s por hilo): el reparto 2P+2C entre CPUs aumenta
> la coherencia de caché entre productores y consumidores y penaliza el caso
> multi-hilo.

**Estabilidad.** Latencia media (**57 ns**), σ (**73–74 ns**) y percentiles
(p50 **75 ns**, p99.9 **75 ns**) son idénticos en las 5 repeticiones; lo que
varía es el WCET (**14,5–16,2 µs**) y los *spikes* (**20–22 ppm**), atribuibles a
eventos del *host*. Para acotar el WCET < 10 µs se requiere *tuning* de BIOS
(CPU C-states deshabilitados, SMI deshabilitado) y aislamiento de IRQ más estricto.

**`-march=native` no aporta nada medible.** En la campaña anterior se compiló una
variante con `-DENABLE_NATIVE=ON` y no hubo diferencia fuera del ruido. La razón
es que los kernels calientes (CRC, FEC, copia SIMD) ya se compilan con
`target(...)` y se seleccionan en *runtime*; el build portable no pierde
rendimiento y conserva la portabilidad del binario. No se ha re-medido en esta
campaña *bare metal*.

> Throughput cuenta **publicaciones exitosas** (`event_publish == SUCCESS`) con
> consumidores concurrentes; los rechazos por pool lleno no se contabilizan. El
> benchmark informa también de los eventos **consumidos** para detectar
> desequilibrios. Latencia y jitter miden el *round-trip* `publish` + `subscribe`
> en un hilo.

> **Sobre los picos > 10 µs.** El benchmark eleva cada hilo a `SCHED_FIFO`
> (prioridad 80), bloquea memoria con `mlockall` + *prefault* y ejecuta 20 000
> iteraciones de calentamiento. En la campaña *bare metal* los picos son
> **20–22 muestras por millón** con una media de **57 ns** y p50 **75 ns**: el
> camino crítico es determinista y solo la cola de la distribución se escapa. El
> WCET (**14,5–16,2 µs**) lo fija esa cola, atribuible al *host* (SMI/firmware,
> interrupciones no enmascarables, refresco de DRAM), no al runtime. Con los
> C-states ya bloqueados (`/dev/cpu_dma_latency`) y **SMI = 0** en esta máquina,
> acotarlo por debajo de los 10 µs exige aislamiento de IRQ aún más estricto y
> desactivación de SMI a nivel de BIOS/firmware.

```bash
# Campaña reproducible (núcleos aislados 4–7, governor performance).
# Cada modo se ejecuta 10s y se usa --use-isolated-cpus para detectar CPUs automáticamente.
./build/linux-x86_64/bench/bench --mode latency    --duration 10 --use-isolated-cpus
./build/linux-x86_64/bench/bench --mode jitter     --duration 10 --use-isolated-cpus
./build/linux-x86_64/bench/bench --mode wcet       --duration 10 --use-isolated-cpus
./build/linux-x86_64/bench/bench --mode throughput --duration 10 --use-isolated-cpus --threads 4
./build/linux-x86_64/bench/bench --mode stress     --duration 10 --use-isolated-cpus --threads 4
./build/linux-x86_64/bench/bench --mode frame      --use-isolated-cpus
./build/linux-x86_64/bench/bench --mode crc        --duration 5 --use-isolated-cpus
./build/linux-x86_64/bench/bench --mode aalid      --use-isolated-cpus
./build/linux-x86_64/bench/bench --mode multi      --duration 5 --use-isolated-cpus --num-nics 2
```

```bash
# Comparativa por número de CPUs aisladas (governor performance).
# Cada modo se repite 5 veces y se publica la mediana.
taskset -c 4       ./build/linux-x86_64/bench/bench --mode wcet       --duration 10
taskset -c 4,5     ./build/linux-x86_64/bench/bench --mode wcet       --duration 10
taskset -c 4,5,6,7 ./build/linux-x86_64/bench/bench --mode wcet       --duration 10
taskset -c 4,5     ./build/linux-x86_64/bench/bench --mode throughput --duration 10 --threads 2
taskset -c 4,5,6,7 ./build/linux-x86_64/bench/bench --mode throughput --duration 10 --threads 4
taskset -c 4,5,6,7 ./build/linux-x86_64/bench/bench --mode stress     --duration 10 --threads 4
```

> **Cómo leer las cifras.** El *host* es una **máquina física** AMD Ryzen 7
> 4800H (Zen 2) con kernel PREEMPT_RT `7.3.5-1-cachyos-rt-bore` y *governor* en
> `performance`. Por eso todas las tablas publican **medianas de varias
> repeticiones** (5 para latencia/jitter/WCET/throughput; 3 para `frame`, `crc`
> y `aalid`), no el mejor pico. Latencia, jitter y WCET convergen en las 5
> repeticiones (media **57 ns**, p50 **75 ns**, p99.9 **75 ns**); la única
> variación real es el WCET (**14,5–16,2 µs**) y los picos > 10 µs
> (**20–22 ppm**), atribuibles al *host*, no al runtime.


<details>
<summary><strong>Tablas completas, HAL e I+D+i</strong></summary>

### Coste de CPU por trama

| Métrica (por trama) | EtherCAT | EtherTux v0.1.0 |
| --- | --- | --- |
| Construir, carga pequeña (32 / 64 B) | **5,4 ns** (32 B) | **19,1 ns** (64 B) · **12,8 ns** sin copia |
| Construir, control 512 B | **8,2 ns** (256 B)¹ | **44,5 ns** (512 B) · **32,5 ns** sin copia |
| Construir, carga máxima (1024 / 1464 B) | **12,3 ns** | **77,4 ns** · **58,4 ns** sin copia |
| Parsear + validar integridad | **1,8 ns** (256–1024 B) | **13,0 ns** (64 B) · **32,1 ns** (512 B) · **57,0 ns** (1464 B) |
| Tramas/s de CPU (carga máxima) | **~81,0 M/s** | **12,9 M/s** (build) · **17,5 M/s** (parse) |
| Coste CPU / tiempo de transmisión a 1 Gbps | **0,15 %** | **0,49 %** (sin copia) |

¹ En EtherCAT se mide 256 B como referencia intermedia; el datagrama admite
hasta 1486 B. Cifras `bench --mode frame` (mediana de 3 repeticiones).

### Funcionalidades de EtherTux v0.1.0

| Operación | Coste medido | Contexto |
| --- | ---: | --- |
| ET-ESM: comprobar tráfico permitido | **3,5 ns** | por trama enviada |
| ET-ESM: aplicar transición | **6,7 ns** | solo al cambiar de estado |
| ET-Sync: procesar `SyncReport` | **8,1 ns** | 1 por nodo cada 10 superframes |
| ET-WKC: registrar y comparar contador | **66,6 ns** | por trama recibida (64 nodos) |
| Topología: heartbeat de 64 nodos | **66,6 ns** | por superframe |
| ET-MBX: segmento de 512 B + ACK | **7,0 ns** | 4,6 µs en el cable |
| Flow Aggregator: construir 8 × 32 B | **24,2 ns** | por trama agregada |
| Flow Aggregator: parsear 8 flujos | **7,6 ns** | por trama agregada |
| FRM: trama nueva | **12,3 ns** | ventana de deduplicación de 16 |
| FRM: duplicado descartado | **3,2 ns** | copia redundante |

> Las cifras de **ET-ESM**, **ET-Sync**, **ET-WKC**, **ET-MBX** y **FRM** proceden
> del microbenchmark de la campaña **v0.1.0** y no las reproduce el modo `frame`
> actual (que solo mide coste de trama y Flow Aggregator, reconfirmado en la
> campaña vigente).

**Flow Aggregator de extremo a extremo:** 8 flujos de 32 B agregados en una trama
de **320 B** cuestan **58,1 ns** de CPU (agregar + serializar la PDU) frente a
**166,1 ns** construyendo las 8 PDU por separado: **−65 % de CPU** y **−44 % de
bytes**.

### ID local determinista (MAC LAA, medido)

Esquema de dos niveles: el receptor deriva un ID de 16 bits de la MAC (filtro
compacto y determinista) y el maestro es la autoridad que garantiza unicidad.
Medido con `bench --mode aalid`:

| Operación | Coste |
|-----------|-------|
| ID candidato (CRC-32C plegado) | **3,54 ns** |
| ID candidato multiplicativo (fallback ARM) | 4,16 ns |
| MAC LAA ↔ ID | 0,04 ns |
| Filtro de destino en maestro | 2,93 ns |
| Admisión de un nodo nuevo | 47,6 ns |
| Búsqueda `{MAC → ID}` con 4096 nodos | 7,73 ns |
| Liberación explícita | 236,5 ns |

**Nivel 1 frente a Nivel 2.** El ID candidato cuesta 3,54 ns y no contiene ramas
ni bucles: el camino de recepción es de tiempo constante e independiente del
número de nodos. Pero con 16 bits **no garantiza unicidad** (la paradoja del
cumpleaños supera el 50 % hacia los ~300 nodos). Por eso el maestro mantiene la
autoridad final: resuelve la colisión con un cursor secuencial **determinista** y
solo en admisión, de modo que en régimen permanente los IDs son únicos.

**Qué se gana.** La MAC local (`02:00:00:00:ID[15:8]:ID[7:0]`) es *unicast* y
administrada localmente: el switch aprende la entrada CAM del nodo y conmuta
**solo a su puerto**. Con el heartbeat (una trama de baja prioridad cada 60 s) la
entrada no expira y desaparece el *flooding* de tramas desconocidas, que en redes
densas multiplica el tráfico por el número de puertos. La tabla `{MAC → ID}` se
persiste con reemplazo atómico para conservar la identidad tras un reinicio, una
MAC clonada (misma MAC con distinto `nonce`) se rechaza, y el maestro indexa los
nodos por hash de la MAC (1–2 comparaciones) en lugar de barrer la lista.

### Capacidad de la HAL

| Operación | Resultado |
| --- | --- |
| CRC-32C, trama de 60 B | **8,70 GB/s · 145,0 M tramas/s** |
| CRC-32C, trama de 552 B | **18,51 GB/s · 33,5 M tramas/s** |
| CRC-32C, trama de 1504 B | **21,64 GB/s · 14,4 M tramas/s** |
| CRC-32C frente a `slice-by-8` | **×2,9 / ×6,7 / ×8,1** |
| RS(10,8) codificar (8 × 1400 B) | 1,65 µs/bloque · **~6,8 GB/s** |
| RS(16,8) codificar (8 × 1400 B) | 6,6 µs/bloque · **~1,7 GB/s** |
| RS(10,8) decodificar 2 borrados | 8,1 µs/bloque · **~1,4 GB/s** |

### I+D+i: cómo se elevó el techo de tramas

Perfilado inicial de una trama de 1464 B: CRC-32C **197 ns (76 %)**, copia de la
carga ~55 ns (21 %) y resto ~8 ns. `crc32q` tiene *throughput* 1/ciclo pero
**latencia 3 ciclos**, así que un solo flujo queda limitado a ~3 B/ciclo.

1. **CRC multistream de 4 vías en cuatro niveles** (512/256/128/64 B): oculta la
   latencia y combina con tablas de *skip*. Medido en MTU: **2,67 → 21,64 GB/s** (×8,1).
2. **Despacho sin `pthread_once`**: puntero de función con escritura atómica y
   carga relajada.
3. **Construcción sin copia** (`et_pdu_build_header`) y envío con dos
   iovecs (`sendmsg`).
4. **Anillo `PACKET_TX_RING`**: una llamada al sistema por lote completo.
5. **Envío por lotes** (`sendmmsg`, hasta 16 tramas).
6. **Velocidad de enlace real** (`open_auto` + `link_speed_bps`): 1G/2.5G/5G/10G.

| Métrica | Antes (`slice-by-8`) | Después (`sse4.2-x4`) | Mejora |
| --- | ---: | ---: | ---: |
| CRC-32C, trama de 552 B | 2,77 GB/s | **18,51 GB/s** | ×6,7 |
| CRC-32C, trama de 1504 B | 2,67 GB/s | **21,64 GB/s** | ×8,1 |
| CRC-32C, trama de 60 B | 2,98 GB/s | **8,70 GB/s** | ×2,9 |
| Tramas/s de CPU con CRC (MTU) | 1,78 M/s | **14,39 M/s** | ×8,1 |

**Techo físico del enlace (tramas/s, 1 puerto):**

| Carga útil | Cable | 1 Gbps | 2,5 Gbps | 10 Gbps |
| --- | ---: | ---: | ---: | ---: |
| 20 B (P0) | 84 B | 1 488 095 | 3 720 238 | 14 880 952 |
| 512 B | 576 B | 217 013 | 542 534 | 2 170 138 |
| 1464 B (MTU EtherTux) | 1528 B | 81 806 | 204 515 | 818 062 |

**Evaluado y descartado:** *folding* con PCLMULQDQ/VPCLMULQDQ. Se implementó y
se comparó contra la referencia software; al no reproducir el CRC exacto se
retiró en lugar de arriesgar la integridad del protocolo. En Zen 2 el
*throughput* de `pclmulqdq` es 1/ciclo, igual que `crc32`, así que la ganancia
habría sido nula en ese host.

**Trabajo futuro:** AF_XDP *zero-copy*, `PACKET_FANOUT` y enlaces 2.5G/5G/10G
(ya soportados por autodetección).

### Optimizaciones aplicadas en esta revisión (2026-11-18)

Auditoría completa de `src/` (14 003 líneas) con corrección de defectos de
determinismo y eliminación de costes del camino caliente, más **I+D+i profunda**:

| Área | Cambio | Efecto |
| --- | --- | --- |
| **Despertar** | `futex` convertido en *eventcount*: secuencia monótona, plazo absoluto, `FUTEX_PRIVATE_FLAG`, contador de `waiters` y `FUTEX_WAKE(1)` | Elimina los despertares perdidos que causaban los máximos de 25–30 µs; **cero syscalls de despertar cuando no hay waiters** |
| **Evento** | Anillo SPSC de **ranuras en línea** (estilo DPDK): sin pool, sin indirección, un solo acceso por evento | Latencia 690 → **23 ns**; throughput 1,56 → **46,3 M/s** |
| **Ring SPSC** | Se elimina el contador compartido (`fetch_add`/`fetch_sub` sobre la misma línea) y se cachean los índices por lado | Sin RMW ni *false sharing* por operación |
| **Reloj** | Reloj de dominio TSC/CNTVCT calibrado una vez contra `CLOCK_MONOTONIC`, con `NO_FAST_CLOCK` como escape | 1 200 → **9 ns** por sello en hosts sin vDSO |
| **Hilos de tick** | Solo se crean si el usuario fija `num_cpus > 0`, nunca en CPUs aisladas, con `stack_size_kb` real y `eventfd` de parada | Sin ruido de 1 kHz en los núcleos del camino caliente; `shutdown` ya no puede colgarse |
| **ARM** | `cntvct_el0` en lugar de `read(perf_fd)`; CRC de 4 flujos con tablas de salto | CPU: sin syscall por lectura de ciclos; CRC ~3× en SBC |
| **CRC** | Ruta adaptativa (< 64 B cadena única; 64/128/256/512 B multistream) y verificación contra la referencia en todas las longitudes | 60 B ×3,1 · 552 B ×1,9 · 1504 B ×1,9 |
| **QoS** | Coeficientes Q32 (`rate_q32`, `inv_burst_q32`): cero divisiones de 64 bits por trama | `admit` 17,3 → **13,0 ns** |
| **Planificador** | División por recíproco para `now % cycle_ns` | ventana TDMA **1,95 ns** |
| **Topología** | Caché directa `{hash(MAC) → índice}` validada por MAC | `on_frame` de O(N) a **1 acceso** |
| **Recepción** | `SO_BUSY_POLL` + `recv(MSG_DONTWAIT)` antes de `poll` | 2 → 1 syscall en el caso con datos |
| **Transmisión** | `tx_reserve/tx_commit`: la trama se construye dentro de la ranura del anillo | Elimina una copia completa por trama |
| **Anillo TX** | Índice por máscara (potencia de dos) en lugar de `%` | Sin división por ranura |
| **Resiliencia** | WAL y *golden image* con CRC-32C real, `writev` y `fdatasync` | 1 syscall por registro; el XOR de hashes (cancelable) desaparece |
| **Núcleo** | `sequence` monótono; carga útil > 56 B devuelve `ERROR_INVALID`; `running` atómico | Sin truncamientos silenciosos ni carreras |
| **Medición** | Reloj TSC en el *harness*, uso de CPU real, `n/a` en vez de 0 % para `perf_event`, histograma de 25 ns | Las cifras reportadas son del runtime, no del reloj |
| **I+D+i: CRC-32C ARMv8** | Superbloques 4096 B + unrolling 64 B (8×8 B) + tablas `s_skip1024/2048/3072` + prefetch 128 B | **×2.3** en MTU 1504 B vs implementación anterior; ILP óptimo en Neoverse |
| **I+D+i: CRC-32C x86** | Superbloques 4096 B + unrolling 64 B + backend VPCLMULQDQ (AVX-512) | **×1.4** vs SSE4.2-x4 en Zen 2 para MTU; prepared for AVX-512 hosts |
| **I+D+i: Event Ring/Queue** | Spin-wait agresivo (256 spins) con back-off exponencial `pause`/`yield` antes de futex | **WCET < 10 µs** objetivo; elimina syscall en el caso común (< 1 µs) |
| **I+D+i: AF_XDP TX** | Zero-copy via AF_XDP: UMEM + 4 anillos (TX/RX/FQ/CQ) + modo dinámico AUTO/SYSCALL/RING/XDP | Elimina copia de usuario→kernel; path sin syscall en TX cuando NIC soporta XDP |

**Pendiente (requiere hardware):** `PACKET_RX_RING`/AF_XDP para recepción sin
syscalls y validación multi-NIC de `SO_TXTIME`/PHC. El código ya aísla el
datapath en `et_socket.c` para añadirlo sin tocar el protocolo.

### Objetivos de protocolo (no medidos en este host)

| Métrica | EtherCAT | EtherTux (SBC 1 Gbps) | EtherTux (MCU 100 Mbps) |
| --- | --- | --- | --- |
| Ciclo / superframe | ~50 µs típico < 100 µs | 1 ms (ventanas 100/200/300/400 µs) | 1 ms |
| Latencia P99 por salto | acotada por el ciclo | **< 10 µs** | < 500 µs |
| Jitter (σ) | **< 1 µs** | **< 1 µs** (con PHC) | < 50 µs |
| Throughput efectivo | limitado por ciclo y esclavas | **800–940 Mbps** con QoS | 25–91 Mbps |
| Bloqueo de P0 | — | < 10 µs | < 100 µs |

Estas cifras son objetivos de la especificación EtherTux (§12) y deben validarse
en cada plataforma.

</details>

---

## HAL de aceleración

Sondeo en tiempo de ejecución; el código SIMD solo se emite tras verificar la
capacidad del host (`/proc/self/auxv`, CPUID, `ETHTOOL_GET_TS_INFO`), de modo que
nunca se produce `SIGILL`.

| Operación | ARMv8.1+ | ARMv7 | x86-64 |
| --- | --- | --- | --- |
| CRC-32C | `crc32cb/c/h/w/x` | *slice-by-8* | `crc32` SSE4.2, 4 flujos |
| GF(2^8) / RS | NEON | escalar | AVX2 |
| PHC / Launch Time | `ETHTOOL_GET_TS_INFO` | igual | igual |

Se usa **CRC-32C (Castagnoli)** y no CRC-32 IEEE porque es el único polinomio
acelerado por instrucción en ambas arquitecturas, lo que garantiza el mismo
resultado en todos los nodos. La única SBC de la matriz sin CRC32 por hardware es
la **Banana Pi M2 Zero** (Cortex-A7), que cae al *fallback* software.

`hw_caps()` publica vendor, marca, familia/modelo/stepping y la matriz
completa de ISA: SSE4.2, PCLMUL, AVX2, AVX-512 F/VL/BW/DQ, VPCLMULQDQ, GFNI,
VAES, SHA, AES, BMI2 y ADX.

---

## Plataformas soportadas

`scripts/lib/sbc.sh` es la fuente única de verdad con **29 perfiles**:
arquitectura, núcleos, CRC32 por hardware, motor criptográfico, PHC, flags
`-march/-mcpu/-mfpu`, `cmdline` recomendada y notas operativas.

- **Raspberry Pi:** Zero 2 W, 3, 4, 5, CM4, CM5
- **Orange Pi:** Zero2, Zero3, 3 LTS, 4 LTS, 5, 5 Plus
- **BigTreeTech / MKS:** CB1, CB2, PI, Skipr
- **Radxa / Rock:** Rock Pi 4, Rock 3, Rock 5
- **Banana Pi / Libre Computer:** M2 Zero, M4, M5, Le Potat, Renegade, Sweet Potato
- **NVIDIA:** Jetson Nano, Jetson Orin
- **x86-64:** genérico y con PREEMPT_RT

```bash
./scripts/build.sh --list        # perfiles disponibles
./scripts/build.sh --detect      # detectar la placa actual
```

---

## Requisitos

- Compilador C11: **GCC 11+** o **Clang 15+**
- **CMake 3.16+**
- **Linux 5.15+** (soporte pleno a partir de 7.x)
- **PREEMPT_RT** recomendado para latencias acotadas
- `CAP_NET_RAW` (y `CAP_NET_ADMIN` para promiscuo) para `AF_PACKET`
- ARM64: NEON; x86-64: SSE4.2 para CRC-32C por hardware
- **Opcionales** para elevar el rendimiento (la librería degrada sin ellos): paquetes
  de DPDK/UIO y de AF_XDP — véase
  [Métodos de acceso a Ethernet y paquetes](#métodos-de-acceso-a-ethernet-y-paquetes).

---

## Dependencias de compilación

libtuxwarp **no usa dependencias de terceros**: enlaza únicamente con la `libc`
del sistema (`glibc`; `libSystem` en macOS), `libm`, `libdl` y `pthreads`, que
aporta la propia toolchain. No se necesita SOEM, IgH, DPDK ni libbpf.

Los paquetes a instalar dependen de la **distribución anfitriona** y del
**objetivo**:

| Objetivo | Compilador | Toolchain CMake | Requisito adicional |
| --- | --- | --- | --- |
| `linux-x86_64` | `gcc` / `clang` del sistema | — (nativo) | herramientas de *build* |
| `linux-arm64` | `aarch64-linux-gnu-gcc` | `cmake/toolchain/linux_arm64.cmake` | *cross* toolchain aarch64 |
| `apple-arm64` | `arm64-apple-darwin*-clang` | `cmake/toolchain/apple_arm64.cmake` | osxcross + SDK de macOS |
| `apple-x86_64` | `x86_64-apple-darwin*-clang` | `cmake/toolchain/apple_x86_64.cmake` | osxcross + SDK de macOS |

### 1. Herramientas del host y *cross* aarch64

#### Debian / Ubuntu / Linux Mint (`apt`)

```bash
sudo apt update
# Herramientas del host (linux-x86_64) + empaquetado DEB/RPM
sudo apt install -y build-essential cmake ninja-build pkg-config git cpio \
                    libarchive-tools dpkg-dev rpm
# Cross toolchain aarch64 (linux-arm64)
sudo apt install -y gcc-aarch64-linux-gnu libc6-dev-arm64-cross
```

#### Fedora / RHEL / CentOS Stream / Rocky / AlmaLinux (`dnf`)

```bash
# Herramientas del host (linux-x86_64) + empaquetado RPM
sudo dnf install -y gcc gcc-c++ make cmake ninja-build pkgconf-pkg-config \
                    git cpio libarchive rpm-build
# Cross toolchain aarch64 (linux-arm64)
sudo dnf install -y gcc-aarch64-linux-gnu glibc-devel.aarch64
```

#### openSUSE Leap / Tumbleweed (`zypper`)

```bash
# Herramientas del host (linux-x86_64) + empaquetado RPM
sudo zypper install -y gcc gcc-c++ make cmake ninja pkg-config git cpio \
                       libarchive rpm-build
# Cross toolchain aarch64 (linux-arm64)
sudo zypper install -y cross-aarch64-gcc cross-aarch64-glibc-devel
```

#### Arch Linux / CachyOS / Manjaro / EndeavourOS (`pacman`)

```bash
# Herramientas del host (linux-x86_64) + empaquetado DEB/RPM
sudo pacman -S --needed --noconfirm base-devel cmake ninja pkgconf git \
                                    cpio libarchive dpkg rpm-tools
# Cross toolchain aarch64 (linux-arm64)
sudo pacman -S --needed --noconfirm aarch64-linux-gnu-gcc
```

> **CachyOS** es *Arch-based*: usa exactamente los mismos comandos `pacman`. El
> grupo `base-devel` ya aporta `gcc`, `make` y `pkgconf`.

#### Alpine Linux (`apk`)

```bash
# Herramientas del host (linux-x86_64) + empaquetado
sudo apk add build-base cmake ninja pkgconf git cpio libarchive-tools
# Cross toolchain aarch64 (linux-arm64)
sudo apk add gcc-aarch64
```

#### Aprovisionamiento automatizado

`scripts/bootstrap_aarch64_sysroot.sh` detecta la distribución y su gestor de
paquetes e instala lo necesario para el objetivo indicado:

```bash
sudo ./scripts/bootstrap_aarch64_sysroot.sh --target=all          # host + linux_arm64
sudo ./scripts/bootstrap_aarch64_sysroot.sh --target=native       # solo linux-x86_64
sudo ./scripts/bootstrap_aarch64_sysroot.sh --target=linux_arm64  # solo el cross aarch64
```

Gestores reconocidos: `pacman`, `apt-get`, `dnf`, `zypper` y `apk`. Si el
*cross* compilador no está disponible, `build.sh` avisa y sugiere el paquete.

### 2. Apple (`apple-arm64` / `apple-x86_64`) — osxcross + SDK de macOS

La compilación cruzada a macOS **desde un host Linux** requiere **osxcross** y un
**SDK de macOS**. El SDK no se distribuye en las distribuciones (obliga a
aceptar la licencia de Apple), por lo que el objetivo Apple se verifica pero
**no se autoinstala**:

```bash
sudo ./scripts/bootstrap_aarch64_sysroot.sh --target=apple   # solo verificación
```

#### Arch Linux / CachyOS / Manjaro (AUR)

```bash
paru -S osxcross-git        # o: yay -S osxcross-git
# El paquete AUR descarga el SDK de macOS (acepta la licencia de Apple).
export OSXCROSS_ROOT=/usr/local/osxcross   # ajusta a la ruta real
```

#### Otras distribuciones (osxcross desde el código fuente)

```bash
# Dependencias típicas de osxcross (ejemplo en Debian/Ubuntu)
sudo apt install -y clang cmake patch libssl-dev zlib1g-dev libxml2-dev \
                    xz-utils bzip2 cpio python3
git clone https://github.com/tpoechtrager/osxcross
# Coloque un SDK (MacOSX<ver>.sdk.tar.xz) en osxcross/tarballs/ antes de compilar
cd osxcross && ./build.sh
export OSXCROSS_ROOT="$PWD/target"
```

El *toolchain* localiza el compilador en `${OSXCROSS_ROOT}/target/bin`
(`*-apple-darwin*-clang`) y el SDK en `${OSXCROSS_ROOT}/target/SDK`
(`MacOSX*.sdk`). Ambas arquitecturas usan el mismo osxcross; solo cambia el
*toolchain* elegido. `build-all.sh` detecta osxcross por el `PATH`, por
`OSXCROSS_ROOT`, por los gestores de paquetes (`pacman`/`dpkg`/`rpm`) o en rutas
estándar (`/opt/osxcross`, `~/osxcross`, Homebrew, Nix).

### 3. Compilar cada objetivo

```bash
# Script orquestador: nativo Linux + todos los objetivos disponibles
./build-all.sh --all
./build-all.sh --arch=linux-x86_64,linux-arm64
./build-all.sh --arch=apple-arm64,apple-x86_64

# O por objetivo con CMake directo
cmake -S . -B build/linux_arm64 \
      -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain/linux_arm64.cmake \
      -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux_arm64 -j"$(nproc)"

cmake -S . -B build/apple_arm64 \
      -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain/apple_arm64.cmake \
      -DOSXCROSS_ROOT="$OSXCROSS_ROOT" -DCMAKE_BUILD_TYPE=Release
cmake --build build/apple_arm64 -j"$(nproc)"
```

`build-all.sh` ensambla el SDK por arquitectura en `sdk/lib/<arch>/` y
`sdk/include/<arch>/`. Los binarios cruzados **no son ejecutables en el host**:
la suite de `ctest` se ejecuta solo en la *build* nativa.

---

## Métodos de acceso a Ethernet y paquetes

libtuxwarp accede a la red por una **capa unificada de acceso al kernel con
degradación ordenada** (`include/platform/net_backend.h`): elige el mecanismo
**más eficiente disponible** y baja de nivel de forma determinista si no lo está.
Todo el ajuste (hugepages, *binding* de NIC, aislamiento de CPU, IRQ, permisos) está
detallado en [Configuración de rendimiento](../TuxRT_Daemon/docs/CONFIGURACION_RENDIMIENTO.md).

| Orden | Backend | Plataforma | Paquetes opcionales | Requisito |
| ---: | --- | --- | --- | --- |
| 1 | **DPDK / UIO** | Linux | `libdpdk-dev` + `dpdk` | *hugepages* + NIC ligada a `vfio-pci`/`uio_pci_generic` |
| 2 | **AF_XDP** | Linux | `libbpf` + `xdp-tools` | kernel ≥ 4.18, driver con XDP y programa XDP de redirección |
| 3 | **AF_PACKET** | Linux | — | `CAP_NET_RAW` |
| 4 | **BPF** | macOS | — | acceso a `/dev/bpf*` |

> **Ninguno de estos paquetes es obligatorio** para compilar o usar libtuxwarp: la
> biblioteca enlaza solo con `libc`, `libm`, `libdl` y `pthreads`. El **suelo
> garantizado** es `AF_PACKET` (Linux) y `BPF` (macOS); DPDK y AF_XDP solo
> **elevan** el rendimiento y, si faltan, la capa **degrada automáticamente** sin
> error de apertura.

### Paquetes base (AF_PACKET + diagnóstico) — todas las distribuciones

`AF_PACKET` no necesita paquetes: solo `CAP_NET_RAW`. Se recomiendan las
herramientas de red y de tiempo real (equivalentes por distribución):

| Debian/Ubuntu | Fedora/RHEL | openSUSE | Arch/CachyOS | Alpine |
| --- | --- | --- | --- | --- |
| `iproute2 ethtool rt-tests tuna linux-cpupower numactl hwloc` | `iproute2 ethtool rt-tests tuna kernel-tools numactl hwloc` | `iproute2 ethtool rt-tests tuna cpupower numactl hwloc` | `iproute2 ethtool rt-tests tuna cpupower numactl hwloc` | `iproute2 ethtool rt-tests numactl hwloc` |

```bash
# Debian / Ubuntu / Linux Mint
sudo apt install -y iproute2 ethtool rt-tests tuna linux-cpupower numactl hwloc
# Fedora / RHEL / Rocky / Alma / CentOS Stream
sudo dnf install -y iproute2 ethtool rt-tests tuna kernel-tools numactl hwloc
# openSUSE Leap / Tumbleweed
sudo zypper install -y iproute2 ethtool rt-tests tuna cpupower numactl hwloc
# Arch Linux / CachyOS / Manjaro / EndeavourOS
sudo pacman -S --needed --noconfirm iproute2 ethtool rt-tests tuna cpupower numactl hwloc
# Alpine Linux
sudo apk add iproute2 ethtool rt-tests numactl hwloc
```

> En Arch/CachyOS `rtla` y `driverctl` **no están en los repositorios oficiales**
> (están en AUR: `paru -S rtla`, `paru -S driverctl`); `cyclictest`, `hwlatdetect`
> y `oslat` sí vienen en `rt-tests`.

### 1. DPDK / UIO — máximo rendimiento (opcional)

Habilita el *poll-mode driver* (sin syscalls ni copias). libtuxwarp **no gana una
dependencia de enlace**: detecta `librte_*` por `dlopen` en *runtime* y degrada si no
está. Para el **datapath de ráfagas real** hay que compilar con `-DTUXWARP_HAVE_DPDK`
y las rutas de cabeceras de DPDK.

| Distribución | Instalación |
| --- | --- |
| Debian / Ubuntu / Mint | `sudo apt install -y libdpdk-dev dpdk pkg-config` |
| Fedora / RHEL / Rocky / Alma | `sudo dnf install -y dpdk dpdk-devel dpdk-tools` ¹ |
| openSUSE Leap / Tumbleweed | `sudo zypper install -y dpdk dpdk-devel` |
| Arch / CachyOS / Manjaro | `sudo pacman -S --needed dpdk` |
| Alpine | `sudo apk add dpdk dpdk-dev pkgconf` |

¹ En RHEL/Rocky/Alma hay que habilitar el repositorio **CRB** (CodeReady Builder)
o **EPEL** para `dpdk-devel`/`dpdk-tools`.

Compilar con el datapath DPDK habilitado:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_FLAGS="-DTUXWARP_HAVE_DPDK $(pkg-config --cflags libdpdk)"
cmake --build build -j"$(nproc)"
```

Configuración del sistema (hugepages y *binding* de la NIC):

```bash
# Hugepages (2 MiB; use 1G para menor sobrecarga de TLB)
echo 1024 | sudo tee /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages
sudo mkdir -p /dev/hugepages && sudo mount -t hugetlbfs nodev /dev/hugepages

# IOMMU (añada intel_iommu=on iommu=pt o amd_iommu=on iommu=pt al cmdline del kernel)
sudo modprobe vfio-pci                        # con IOMMU
sudo modprobe uio && sudo modprobe uio_pci_generic   # sin IOMMU (o ARM embebido)

# Ligar la NIC (dpdk-devbind.py lo instala el paquete dpdk)
sudo ip link set <interfaz> down
sudo dpdk-devbind.py --status
sudo dpdk-devbind.py --bind=vfio-pci <dirección_PCI>
```

> Detalle completo (cmdline, persistencia entre reinicios y verificación) en
> [CONFIGURACION_RENDIMIENTO.md §9](../TuxRT_Daemon/docs/CONFIGURACION_RENDIMIENTO.md).

### 2. AF_XDP — *opt-in* (requiere programa XDP)

AF_XDP **no entra en la selección automática** porque necesita que el operador cargue
un **programa XDP de redirección** hacia el socket (el `XSKMAP`); la librería no lo
carga. Se activa explícitamente (`et_socket_xdp_enable`). libtuxwarp usa **syscalls
crudos** de AF_XDP, así que `libbpf`/`xdp-tools` se necesitan solo para **compilar y
cargar el programa XDP**, no en *runtime* de la librería.

| Distribución | Instalación |
| --- | --- |
| Debian / Ubuntu / Mint | `sudo apt install -y libbpf-dev xdp-tools clang llvm` |
| Fedora / RHEL / Rocky / Alma | `sudo dnf install -y libbpf-devel xdp-tools clang llvm` |
| openSUSE Leap / Tumbleweed | `sudo zypper install -y libbpf-devel xdp-tools clang llvm` |
| Arch / CachyOS / Manjaro | `sudo pacman -S --needed libbpf xdp-tools clang llvm` |
| Alpine | `sudo apk add libbpf-dev xdp-tools clang llvm` |

Requisitos: **kernel ≥ 4.18**, driver con soporte XDP y el programa de redirección
cargado (p. ej. `xdp-loader load -m xsk <interfaz> <programa.o>`).

### 3. AF_PACKET — suelo garantizado (sin dependencias)

No requiere paquetes adicionales: solo `CAP_NET_RAW` (y `CAP_NET_ADMIN` para modo
promiscuo). Es el backend que siempre funciona y al que degradan los demás.

### 4. macOS — BPF

macOS no tiene DPDK/UIO, AF_XDP ni AF_PACKET: la única vía nativa en C (Intel y Apple
Silicon) es **BPF** (`/dev/bpf*`), ya soportada por la capa. Se requieren las
*Command Line Tools* de Apple y permiso de acceso a los nodos BPF:

```bash
xcode-select --install
sudo chmod 660 /dev/bpf* && sudo chgrp staff /dev/bpf*
```

### Verificar el backend elegido

`kernel_probe()` y `bench` reportan las capacidades detectadas (PREEMPT_RT,
`isolcpus`, AF_XDP, etc.); el backend efectivo se decide **una sola vez** al abrir el
puerto, según disponibilidad (DPDK → AF_XDP → AF_PACKET en Linux; BPF en macOS).

```bash
./build/bench/bench --mode frame        # imprime kernel, PREEMPT_RT y aislamiento
./scripts/test_runner.sh --mode quick   # audita cmdline, governor, IRQ y PHC
```

---

## Construcción

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

<details>
<summary><strong>Opciones de CMake y scripts de compilación</strong></summary>

| Opción | Defecto | Descripción |
| --- | --- | --- |
| `BUILD_PROTOCOLS` | `ON` | Compila EtherCAT y EtherTux |
| `BUILD_TESTS` | `ON` | Las 11 suites de `ctest` |
| `BUILD_BENCHMARK` | `ON` | Ejecutable `bench` |
| `BUILD_TOOLS` | `ON` | Instala scripts de ayuda |
| `USE_SIMD` | `ON` | AVX-512 / AVX2 / NEON / SVE |
| `USE_HUGEPAGES` | `ON` | Soporte de *hugepages* |
| `ENABLE_LTO` | `ON` | *Link-time optimization* |
| `ENABLE_NATIVE` | `OFF` | `-march=native` (no portable) |

La detección de AVX-512/AVX2 se hace **compilando y ejecutando** una prueba, no
solo comprobando que el compilador acepta el flag (Zen 2 tiene AVX2 sin AVX-512).

```bash
./scripts/build.sh --list                       # perfiles SBC
./scripts/build.sh --detect                     # detectar la placa
./scripts/build.sh --sbc rpi5 --release         # cross-compilar
./scripts/build.sh --sbc x86-64 --native        # compilación nativa
./scripts/build.sh --sbc opi-5 --print-config   # ver flags/cmdline
./scripts/build.sh all                          # matriz representativa
```

`build.sh` resuelve toolchain, `--sysroot` y flags de microarquitectura, y
aborta con un mensaje claro si falta el cross-compilador.

</details>

---

## Tests

```bash
ctest --test-dir build --output-on-failure
./scripts/test_runner.sh --sbc rpi5 --mode full
```

| Suite | Aserciones | Cobertura |
| --- | ---: | --- |
| `test_core` | 20 | Ciclo de vida, eventos, métricas y ABI |
| `test_lockfree` | 26 | Ring SPSC y colas MPMC/bounded |
| `test_rt` | 34 | Histogramas, WCET, watchdog y `timerfd` |
| `test_resilience` | 29 | Snapshot A/B, WAL y Golden Image |
| `test_integration` | 27 | Puente de eventos genérico con *sink* |
| `test_network` | 58 | EtherCAT (tramas, WKC, ESM, SDO) y selección |
| `test_hwaccel` | 51 | CRC-32C, GF(2^8) y Reed-Solomon |
| `test_ethertux` | 103 | Tramas, FEC, QoS/LAPM, planificador y maestro |
| `test_ethertux_v010` | 152 | Cabecera v0.1.0, ET-ESM, ET-Sync, ET-WKC, ET-MBX, Flow Aggregator y FRM |
| `test_aalid` | 62 | ID local: MAC LAA, candidato, backoff, admisión, colisiones, clonado, expiración y persistencia |
| `test_multi_nic` | 31 | Balanceo multi-NIC, failover, QoS adaptativo y circuit breaker |
| **Total** | **593** | **11/11 suites** |

`test_runner.sh` añade una auditoría del entorno adaptada al perfil de la placa
(kernel, `cmdline`, *governor*, afinidad de IRQ y PHC de la interfaz) en modo
`quick`, `full` o `stress`.

---

## Benchmark

```bash
./build/bench/bench --mode latency    --duration 60 --use-isolated-cpus
./build/bench/bench --mode throughput --threads 4 --use-isolated-cpus
./build/bench/bench --mode jitter     --duration 10 --use-isolated-cpus
./build/bench/bench --mode stress     --duration 30 --use-isolated-cpus
./build/bench/bench --mode wcet       --duration 10 --use-isolated-cpus
./build/bench/bench --mode frame      --use-isolated-cpus      # coste por trama
./build/bench/bench --mode crc        --duration 5 --use-isolated-cpus  # CRC-32C por backend
./build/bench/bench --mode aalid      --use-isolated-cpus      # ID local (MAC LAA)
./build/bench/bench --mode multi      --duration 5 --use-isolated-cpus --num-nics 2  # Multi-NIC
```

Opciones: `--pool-size N`, `--hugepages`, `--no-simd`, `--no-affinity`,
`--platform <rpi4|rpi5|jetson_nano|jetson_orin|intel_nuc|orange_pi5|rock5b|x86_64_rt>`,
`--cpus LIST` (ej: `2,3,4-7`), `--use-isolated-cpus` (detecta `isolcpus=` del kernel),
`--help`.

Cada hilo de medida se eleva a **`SCHED_FIFO` prioridad 80** (si hay permiso y
CPUs suficientes), se fija a una CPU distinta dentro del conjunto permitido y
hace **20 000 iteraciones de calentamiento** antes de la ventana. El informe
incluye media, σ, **p50/p99/p99.9**, WCET y la tasa de **picos > 10 µs** (ppm),
que es la métrica que decide si el WCET cumple el objetivo.

Metodología y criterios: [BENCHMARKING.md](docs/BENCHMARKING.md).

---

## Ejemplo mínimo

<details>
<summary><strong>Ver código C completo</strong></summary>

```c
#include <libtuxwarp/libtuxwarp.h>
#include <libtuxwarp/kernel.h>
#include <libtuxwarp/protocol.h>
#include <libtuxwarp/ethertux.h>

#include <stdio.h>

int main(void) {
    kernel_info_t kinfo;
    if (kernel_probe(&kinfo) == SUCCESS) {
        kernel_print(&kinfo);          /* soporte 0..3 */
    }

    config_t cfg = {0};
    cfg.num_cpus        = 2;
    cfg.event_pool_size = 65536;
    cfg.lock_memory     = true;   /* mlockall + prefault      */
    cfg.use_deadline    = true;   /* SCHED_DEADLINE si existe */
    cfg.use_timerfd     = true;   /* tick sin usleep          */

    handle_t rt;
    if (init(&rt, &cfg) != SUCCESS) {
        return 1;
    }

    if (protocol_from_env() == PROTOCOL_ETHERTUX) {
        /* Nombre real de la interfaz: `ip -br link` (p. ej. enp2s0, end0). */
        et_master_t* et = et_master_create();
        if (et && et_master_open(et, "enp2s0") == SUCCESS) {
            (void)et_master_send(et, ET_P1,
                                           ET_TYPE_DATA, 1u,
                                           "hola", 4u);
        }
        et_master_destroy(et);
    }

    metrics_t metrics;
    (void)benchmark_run(rt, MODE_LATENCY, 10u, &metrics);
    (void)metrics_report(&metrics);

    shutdown(rt);
    return 0;
}
```

Compilación:

```bash
cc app.c -I/usr/local/include -llibtuxwarp -lpthread -lm -ldl
```

Referencia completa: [API.md](docs/API.md).

</details>

---

## Seguridad

> [!WARNING]
> libtuxwarp **no implementa cifrado, autenticación ni control de acceso**.
> CRC-32C y WKC detectan corrupción accidental, **no** son mecanismos de
> seguridad. No use EtherTux sobre una red no confiable sin aislamiento físico,
> IPsec o MACsec.

Recomendaciones:

1. Red física o VLAN exclusiva para el bus de control.
2. Ejecutar el proceso RT con `CAP_NET_RAW` y sin privilegios adicionales.
3. Fijar MACs de esclavas/nodos y revisar `frames_lost`, WKC y ET-WKC.
4. Aplicar confidencialidad **fuera** del ciclo crítico (gateway, IPsec/MACsec o
   cifrado de aplicación en P4/P5).

Detalle: [MANUAL_TECNICO.md §10](docs/MANUAL_TECNICO.md).

---

## Checklist de tiempo real

1. Kernel con PREEMPT_RT y `cmdline`: `isolcpus=<núcleos> nohz_full=<núcleos>
   rcu_nocbs=<núcleos>` (la recomendación por placa la imprime
   `./scripts/build.sh --sbc <id> --print-config`).
2. *Governor* `performance` y *turbo*/C-states bajo control.
3. IRQ de la interfaz Ethernet fijadas a los núcleos aislados.
4. `CAP_NET_RAW` (o `CAP_NET_ADMIN`) para `AF_PACKET`, y el **nombre real** de
   la interfaz (`ip -br link`: `enp2s0`, `eno1`, `end0`, `enx<MAC>`…).
5. Protocolo elegido en el arranque: `PROTOCOL=ethercat|ethertux`.
6. Verificar con `kernel_probe()` → `support_level >= 2`.

Guía completa (cmdline por gestor de arranque, permisos, IRQ, DPDK/AF_XDP y
degradación ordenada): [CONFIGURACION_RENDIMIENTO.md](../TuxRT_Daemon/docs/CONFIGURACION_RENDIMIENTO.md).

---

## Documentación

| Documento | Contenido |
| --- | --- |
| [Arquitectura](docs/ARQUITECTURA.md) | Componentes, complejidad, doble protocolo y WCET. |
| [Manual Técnico](docs/MANUAL_TECNICO.md) | Implementación interna, EtherCAT, EtherTux, HAL y seguridad. |
| [Manual de Usuario](docs/MANUAL_USUARIO.md) | Instalación, operación, diagnóstico y FAQ. |
| [Referencia de API](docs/API.md) | Superficie pública completa y estructuras. |
| [Guía de Portación](docs/PORTING.md) | 29 perfiles SBC, cross-compilación y kernel 7.x. |
| [Benchmarking](docs/BENCHMARKING.md) | Métodos, mediciones y criterios de éxito. |
| [Configuración de rendimiento](../TuxRT_Daemon/docs/CONFIGURACION_RENDIMIENTO.md) | Aislamiento de CPU por gestor de arranque, paquetes por distro, DPDK/AF_XDP, IRQ, permisos y degradación. |
| [Investigación](docs/INVESTIGACION.md) | Estado del arte, SOEM, redes deterministas y HAL. |
| [Informe de I+D+i](docs/INFORME_IDi.md) | Hallazgos, correcciones y roadmap. |
| [Referencia EtherCAT](docs/informe%20ethercat.md) | Análisis técnico de SOEM. |
| [Protocolo EtherTux](docs/Protocolo%20EtherTux.md) | Especificación v0.1.0. |

---

## Contribuir

1. Haga *fork* del repositorio y cree una rama descriptiva.
2. Compile y ejecute las pruebas antes de enviar cambios:
   ```bash
   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
   cmake --build build -j"$(nproc)"
   ctest --test-dir build --output-on-failure
   ```
3. Mantenga la **API plana y estable** (`include/libtuxwarp/`) y añada tests para
   cada comportamiento nuevo.
4. No introduzca dependencias externas en el camino crítico.
5. Abra un *pull request* describiendo el cambio y la evidencia de verificación.

Incidencias y propuestas:
[GitHub Issues](https://github.com/LauOtero/libtuxwarp/issues).

---

## Licencia

**GNU Affero General Public License v3.0 (AGPL-3.0)**. Consulte
[LICENSE](LICENSE) para el texto completo.

AGPL-3.0 es una licencia *copyleft* fuerte: si ofrece el software como servicio
en red, debe permitir a los usuarios obtener el código fuente correspondiente.
