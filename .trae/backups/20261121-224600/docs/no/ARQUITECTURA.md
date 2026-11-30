# Arquitectura de libtuxwarp — Sistema de Tiempo Real Determinista

---

## 1. Visión General

**libtuxwarp** es una biblioteca C11 de tiempo real determinista para Linux que implementa:

- **Protocolo EtherTux (0x88B5)** + **EtherCAT (0x88A4)** — protocolos mutuamente excluyentes
- **Anillo SPSC lock-free** (ranuras en línea, cero malloc)
- **Cola MPMC acotada opcional** (Vyukov, sin ABA)
- **Eventcount sobre futex privado** (spin acotado + sleep cíclico TDMA)
- **HAL de aceleración hardware** (CRC-32C SIMD, GF(2⁸) Reed-Solomon)
- **Resiliencia**: Snapshot A/B (seqlock), WAL transaccional, golden image atómico
- **QoS jerárquico**: 6 prioridades, token buckets, backpressure, LAPM
- **ID local determinista** (AALID): Nivel 1 (CRC-32C plegado) + Nivel 2 (hash abierto + bitmap)
- **Benchmarking integral**: 10 modos, métricas de latencia, jitter, WCET, throughput, CRC, frame, AALID

**ABI estable** (v0.1.0, `ABI_VERSION = 0x000100`) — exporta símbolos `*` únicamente; librería autónoma, sin dependencia de ninguna librería core.

---

## 2. Pilas de Software (4 Pilares)

| Pilar | Incluye | Comentario |
|-------|---------|------------|
| **F1** | `src/transport/` + `src/protocols/` | EtherCAT, EtherTux, UDP, AF_XDP, buffers, framing |
| **F2** | `src/core/` | Determinismo: `mem.c`, `ring.c`, `bounded.c`, `obs.c`, `sched.c`, `rt.c` |
| **F3** | `src/hwaccel/` | Aceleración: CRC-32C (SSE4.2/AVX2/AVX512/NEON/ARMv8), GF(2⁸), Reed-Solomon |
| **F4** | `src/resilience/` | Recuperación: snapshot A/B, WAL, golden image, watchdog, WKC, FEC, FRM |

> **Nota:** `src/benchmark/` y `src/integration/` son transversales.

---

## 3. Estructura de Directorios

### `include/` — Headers públicos (ABI estable)

| Subcarpeta | Contenido |
|------------|-----------|
| `include/libtuxwarp/` | `libtuxwarp.h` — API principal, tipos opacos, `status_t`, `config_t`, `metrics_t` |
| `include/api/` | `abi.h` (contrato), `tuxrt.h` (bridge), `rt.h` (histograma, watchdog, timerfd), `resilience.h` |
| `include/concurrency/` | `ring.h` (SPSC), `bounded.h` (Vyukov MPMC), `mpmc.h`, `obs.h` (eventcount), `tuxwarp_sched.h` |
| `include/memory/` | `mem.h` (mlockall, hugepages, pools) |
| `include/hardware/` | `power.h` (C-states, RT throttling, max safe threads), `irq.h` (IRQ affinity), `kernel.h` (sondéos, kernel_info_t) |
| `include/protocols/` | `ethertux.h`, `ethercat.h`, `protocol.h` |
| `include/simd/` | `simd.h` (memcpy optimizado AVX-512/AVX2/NEON/SVE) |
| `include/utils/` | utilidades varias |
| `include/sdk/` | SDK C-ÁBI estable (`tuxwarp_sdk.h`, tipos opacos) — **Exención**: La SDK generada en `sdk/include/libtuxwarp/` tiene estructura propia para distribución externa |

> **Excepción SDK**: La SDK distribuible está en `sdk/include/libtuxwarp/` con estructura propia para distribución externa.

### `src/` — Implementaciones

| Subcarpeta | Contenido |
|------------|-----------|
| `src/core/` | `core.c` (inicialización, publish/subscribe, worker), `rt.c` (histograma, watchdog, timerfd), `resilience.c` (snapshot, WAL, golden), `mem.c`, `ring.c`, `bounded.c`, `obs.c`, `sched.c` |
| `src/benchmark/` | `benchmark.c` (micro-benchmarks: latency, throughput, jitter, stress, wcet, crc, frame, aalid, af_xdp, irq_smi, hwaccel; calibración RDTSC, safeguards anti-freeze) |
| `src/integration/` | `bridge.c` (puente de eventos genérico y desacoplado) |
| `src/transport/` | `transport.c`, `transport_ethertux.c`, `transport_ethercat.c` (capas transporte, phsync) |
| `src/protocols/` | EtherTux: `et_frame.c`, `et_fec.c`, `et_qos.c`, `et_sched.c`, `et_esm.c`, `et_sync.c`, `et_topology.c`, `et_mbx.c`, `et_flowagg.c`, `et_frm.c`, `et_socket.c`, `et_master.c`, `et_slave.c`, `et_aalid.c`; EtherCAT: `ec_frame.c`, `ec_socket.c`, `ec_master.c`, `ec_slave.c`, `ec_dc.c`, `ec_mailbox.c` |
| `src/hwaccel/` | `hwaccel.c` (CRC-32C backends, GF(2⁸), Reed-Solomon SIMD) |
| `src/simd/` | `simd.c` (memcpy optimizado AVX-512/AVX2/NEON/SVE) |
| `src/hardware/` | `power.c` (C-states, RT throttling, max safe threads), `irq.c` (IRQ affinity), `kernel.c` (kernel_probe, detección aislamiento tri-capa) |
| `src/resilience/` | `resilience.c` (snapshot A/B, WAL, golden image, watchdog) |

> **Nota:** `src/benchmark/` y `src/integration/` son transversales; `src/transport/` y `src/protocols/` forman el pilar F1.

## 4. Determinismo y Tiempo Real (RT-1..RT-8)

| Requisito | Implementación | Archivo |
|-----------|----------------|---------|
| **RT-1** | SCHED_DEADLINE con presupuesto/periodo; fallback a SCHED_FIFO | `src/core/core.c` (`worker_apply_policy`) |
| **RT-2** | `event_publish` **sin malloc**: escribe directamente en ranura del anillo (cero pool, cero punteros) | `src/core/core.c` (`event_publish`) |
| **RT-3** | `mlockall` + *prefault* del pool + *hugepages* opcionales (sin page faults en caliente) | `src/core/core.c` (inicialización), `src/memory/mem.c` |
| **RT-4** | Sondeo de aislamiento de CPU (`isolcpus`, `nohz_full`, `rcu_nocbs`); advertencia si incompleto | `src/core/core.c` (`filter_worker_cpus`, `sched_isolation_probe`) |
| **RT-5** | Pico < 10 µs en host de referencia (Ryzen 7 4800H + PREEMPT_RT) | Benchmarks |
| **RT-6** | Histograma de latencia para publicar **WCET/percentiles MEDIDOS** | `src/core/rt.c` (`hist_t`) |
| **RT-7** | N/A |
| **RT-8** | Fuente de tick periódico por `timerfd` (sin busy-wait) | `src/core/rt.c` (`tick_t`) |

---

## 5. Memoria — Gestión Estática (sin `malloc` en runtime)

### 5.1 Pools Pre-asignados
- **Event pool**: `config_t.event_pool_size` (defecto 65536 ranuras)
- **Mem pools**: `mem_pool_t` para bloques MPMC (opcional)
- **Hugepages 2 MiB**: opcional vía `config_t.use_hugepages_2mb`
- **NUMA-aware**: `config_t.use_numa_aware` (política de colación)

### 5.2 Alineación de Línea de Caché
```c
#define CACHE_LINE 64
#define CACHE_ALIGNED __attribute__((aligned(CACHE_LINE)))
```
- `event_t`: 128 B (64 B datos + 64 B metadata: sequence, timestamp, cpu_id)
- Estructuras de camino caliente alineadas a 64 B

### 5.3 Eventcount (B-1) — Spin + Futex + TDMA
```c
#define EVENTCOUNT_MAX_SPINS 256  // ~1-2 µs en x86
```
- **Spin acotado**: back-off exponencial (`pause`/`yield`) con re-check de deadline cada 32 spins
- **Futex privado**: `FUTEX_WAIT | FUTEX_PRIVATE_FLAG` + timeout absoluto
- **TDMA**: si `cycle_period_ns` > 0, dormir hasta `spin_guard_ns` antes del deadline cíclico

### 5.4 Worker Threads (RT-8)
- **Solo si `num_cpus > 0`** (B-2): nunca creados por defecto
- **Nunca sobre CPUs aisladas** (filtrado con `sched_cpu_is_isolated()`)
- **Tamaño de pila configurable** (`stack_size_kb`, defecto 256 KB)
- **Stop eventfd** (B-3): shutdown nunca se cuelga

---

## 6. Protocolos de Comunicación

### 6.1 EtherTux (0x88B5) — Protocolo Nativo

| Campo | Tamaño | Descripción |
|-------|--------|-------------|
| Type | 1 B | 0x01–0x0C (DATA, FEC, CONTROL, SYNC, LAPM, DISCOVERY, SYNC_CALIBRATED, STATE_CHANGE, MAILBOX_DATA, MAILBOX_ACK, SYNC_REPORT, TOPO_CHECK) |
| Priority | 1 B | P0–P5 (0x00–0x05) |
| Flags | 1 B | FEC | Preemptable | Express | Discovery | FRM |
| State | 1 B | Estado ET-ESM del emisor |
| FlowID | 1 B | Identificador de flujo |
| SeqNum | 4 B | Número de secuencia |
| TxTimestamp | 8 B | Timestamp de transmisión (ns) |
| ET-WKC | 2 B | Nodos que procesaron la trama |
| BlockID | 2 B | (bloque << 8) \| índice dentro del bloque |
| FlowCount | 1 B | 1 = sin agregación |
| CRC32 | 4 B | CRC-32C de cabecera + carga útil |

**CRC-32C**: Campo a cero durante cálculo; aceleración por instrucción (SSE4.2/x4, ARMv8.1, slice-by-16).

### 6.2 EtherCAT (0x88A4) — Compatibilidad

- **Datagramas**: 0x01–0x0F (AoE, CoE, FoE, SoE, VoE, EoE, MBX, Vendor-specific)
- **WKC**: Working Counter (nodos que procesaron)
- **DC**: Distributed Clocks (sincronización hardware)
- **Mailbox**: comunicación acotada entre master y slave

### 6.3 Flow Aggregator (§7.6)

```c
[FlowID 1B][longitud 2B LE][datos ...] ...
```
- Reduce overhead de cabecera: `FlowCount > 1`
- `et_flowagg_build()`: serializa múltiples flujos
- `et_flowagg_parse()`: desvía a vistas
- Ahorro: `saved_bytes = count * per_frame - (per_frame + count * 3)`

### 6.4 QoS Jerárquico (6 prioridades)

| Prioridad | Políticas | Bucket (bytes/s) | Burst | Degradación |
|-----------|-----------|------------------|-------|-------------|
| **P0** | express, nunca se descarta | 5 MB/s | 4 KiB | backpressure |
| **P1** | express | 5 MB/s | 8 KiB | → P2 |
| **P2** | time-triggered | 50 MB/s | 64 KiB | → P4 |
| **P3** | rate-limited | 30 MB/s | 128 KiB | → P4 |
| **P4** | rate-limited | 20 MB/s | 128 KiB | → P5 |
| **P5** | best-effort (drop-tail) | 15 MB/s | 256 KiB | — |

- **Token bucket**: refill lazy (cada 1 ms) + Q32 fixed-point arithmetic
- **LAPM**: histéresis (80% → 60%), migración automática de flujos

### 6.5 AALID — ID Local Determinista (2 niveles)

#### Nivel 1 (Camino Crítico — Receptor)
```c
uint16_t et_aalid_candidate(const uint8_t mac[6]) {
    return crc32c_raw(0xFFFFFFFF, mac, 6) ^ (crc >> 16);  // XOR plegado
}
```
- **Sin ramas, sin bucles**, coste constante
- **No garantiza unicidad**: paradoja del cumpleaños → colisión > 50% a ~300 nodos

#### Nivel 2 (Admisión — Fuera del Superframe)
- Tabla hash abierta + bitmap de IDs ocupados
- **Cursor secuencial determinista** (`next_free_hint`) para reutilizar huecos
- **Backoff derivado del CRC de la MAC** (igual para misma secuencia de llegadas)
- **Heartbeat**: 10 min grace period, expiración atómica

---

## 7. Aceleración por Hardware (hwaccel)

### 7.1 CRC-32C (Castagnoli) — Backends

| Backend | Arquitectura | GB/s (60 B) | GB/s (1504 B) | Ganancia vs slice-by-8 |
|---------|--------------|-------------|---------------|------------------------|
| `slice-by-8` | Software | 3.39 | 3.14 | 1.0× (referencia) |
| `sse4.2-x4` | x86-64 SSE4.2 | 15.06 | 23.55 | ×1.4 / ×1.4 |
| `avx2-sw16` | x86-64 AVX2 | ~5 | ~10 | ×1.5 / ×3.2 |
| `vpclmulqdq` | x86-64 AVX512+VPCLMUL | 4.87 | 4.41 | ×1.4 / ×1.4 |
| `armv8-crc` | ARMv8.1 CRC32C | 4.87 | 4.41 | ×1.4 / ×1.4 |
| `neon-sw16` | ARM NEON | ~1.8 | ~3.5 | ×0.5 / ×1.1 |

**Optimizaciones clave**:
- Superbloques 4096 B para mejor ILP y prefetch
- Loop unrolled 64 B (8×8 byte) en x86
- Saltos constantes (skip tables): `s_skip64`, `s_skip128`, ..., `s_skip3072`
- Recíproco para división por `bucket_ns` en histograma (evita `idiv` por muestra)

### 7.2 GF(2⁸) — Reed-Solomon Sistemático

```c
G = [I_K ; C]   C[p][j] = 1 / ((K+p) XOR j)  // Cauchy MDS
```
- **Todas las submatrices cuadradas invertibles** → código MDS
- **Decodificación**: resuelve solo los `d` datos ausentes (sistema `d×d`)
- **Tile**: `TUXWARP_RS_TILE = 256` (optimización SIMD)
- **Verificación opcional**: `TUXWARP_RS_DECODE_VERIFY = 1`

### 7.3 PHC / Launch-Time
- **PHC**: `/dev/ptpN` vía `ETHTOOL_GET_TS_INFO` + `SOF_TIMESTAMPING_TX_HARDWARE`
- **Launch-Time**: `igc`/`igb` drivers (out-of-band packet timestamp)
- **Fallback**: `CLOCK_MONOTONIC` puro (no bloqueante)

---

## 8. Resiliencia (RS-1..RS-6)

| Requisito | Implementación | Detalles |
|-----------|----------------|----------|
| **RS-1** | **Snapshot A/B + seqlock** | `snapshot_t`: doble buffer alineado, `seq` par = válido, impar = escritura |
| **RS-2** | **CRC-32C integral** (no XOR) | `record_crc()`: `~crc32c(seq || payload)`; detecta reordenamiento |
| **RS-3** | **WAL transaccional** | `wal_t`: `writev(header + payload)` + `fdatasync` por lotes; recuperación idempotente |
| **RS-4** | **Watchdog software + HW** | `watchdog_t`: `last_kick_ns`, `timeout_ns`; `watchdog_hw_available()` |
| **RS-5** | **FEC Reed-Solomon (RS)** | `rs_encode()`, `rs_decode()`; verificación opcional |
| **RS-6** | **Golden image atómico** | `golden_save()`: write + CRC trailer + `fsync` + `rename` atómico + `fsync(dir)` |

---

## 9. Benchmarking — Marco de Métricas

### 9.1 Métricas Publicadas (`metrics_t`)

| Campo | Unidad | Descripción |
|-------|--------|-------------|
| `total_events` | — | Eventos publicados/consumidos |
| `wcet_ns` | ns | Peor caso medido |
| `best_case_ns` | ns | Mejor caso |
| `min_latency_ns` | ns | Mínimo |
| `max_latency_ns` | ns | Máximo |
| `avg_latency_ns` | ns | Media |
| `stddev_ns` | ns | Desviación estándar (jitter) |
| `p50_ns` | ns | Mediana |
| `p99_ns` | ns | Percentil 99 |
| `p999_ns` | ns | Percentil 99.9 |
| `latency_spikes` | — | Muestras > 10 µs |
| `cpu_usage_percent` | % | Uso de CPU |
| `cache_miss_rate` | % | Tasa de miss de caché |
| `memory_bandwidth_mbps` | MB/s | Ancho de banda |

### 9.2 Modos de `bench`

| Modo | Comando | Qué mide |
|------|---------|----------|
| **Latencia** | `--mode latency` | Round-trip publish/subscribe + métricas |
| **Throughput** | `--mode throughput --threads N` | Eventos/s sostenidos (1P+1C) |
| **Jitter** | `--mode jitter` | Distribución y desviación |
| **Estrés** | `--mode stress` | Estabilidad bajo carga |
| **WCET** | `--mode wcet` | Peor caso + histograma |
| **CRC** | `--mode crc --duration S` | GB/s y tramas/s por backend |
| **Frame** | `--mode frame` | Construir/parsear por trama, QoS, TDMA |
| **AALID** | `--mode aalid` | ID candidato, filtro, admisión (2 niveles) |
| **IRQ-SMI** | `--mode irq_smi` | IRQ affinity, SMI detection, DRAM refresh |
| **AF_XDP** | `--mode af_xdp` | Zero-copy TX path |

### 9.3 Inicialización por Hilo (código fuente: `src/benchmark/benchmark.c`)

1. **Fija a CPU distinta** (`bench_pin_current()`): `sched_getaffinity` + reparto por índice, evita que productor y consumidor caigan en el mismo núcleo. En `MODE_THROUGHPUT` los productores **no** se fijan (evita hambruna).
2. **Eleva a `SCHED_FIFO` prioridad 80** (`bench_apply_rt()` → `sched_set_fifo_current`). Si no se permite, continúa en `SCHED_OTHER`. Se omite a propósito cuando `allowed_cpus < num_threads` (líneas 686-690).
3. **Calienta 20 000 iteraciones** `publish` + `subscribe` via `bench_warmup()` (productores throughput: 2 000).
4. **Memoria bloqueada** (`mlockall` + *prefault*) — sin page faults en caliente.
5. **Histograma resolución 25 ns** (`hist_init(&hist, 25)`) — bucket de 100 ns perdería distribución.
6. **Uso CPU real** via `CLOCK_THREAD_CPUTIME_ID` (no 0 % ficticio), reportado en `metrics.cpu_usage_percent`.

### 9.3.1 Safeguards Anti-Freeze (NUEVO: `benchmark_run_ex()`)

`benchmark_run_ex()` implementa 5 capas de protección contra congelación del sistema:

| Capa | Función | Detalle |
|------|---------|---------|
| **1. RT Throttling** | `power_rt_throttling_active()` | Verifica `kernel.sched_rt_runtime_us` ≠ -1. Si DESACTIVADO: `WARNING` + sugerencia `sysctl -w kernel.sched_rt_runtime_us=950000` |
| **2. Máx. hilos RT seguros** | `power_max_safe_rt_threads()` | `total_cpus = sysconf(_SC_NPROCESSORS_ONLN)`, `isolated_count = bench_allowed_cpus()`. Deja 1 CPU no-RT para housekeeping. Limita `effective_threads` emitiendo `WARNING` |
| **3. Timeout robusto** | `clock_nanosleep(TIMER_ABSTIME)` | Deadline absoluto en `CLOCK_MONOTONIC`, rearma ante `EINTR`, evita drift de `sleep()` |
| **4. Join con timeout** | `pthread_timedjoin_np()` | Deadline: `duration_sec + 5s`. Si `ETIMEDOUT`: `WARNING` + `pthread_cancel()` + `pthread_join()` |
| **5. Flag atómico** | `_Atomic bool running` | Publicado con `memory_order_acquire/release`, sin carrera de datos, parada cooperativa limpia |

### 9.3.2 Detección CPUs Aisladas (Tri-capa)

`detect_isolated_cpus()` (líneas 549-566) en orden de prioridad:

| Capa | Fuente | Descripción |
|------|--------|-------------|
| **1. Sysfs** | `/sys/devices/system/cpu/isolated` | Canónica: lo que kernel expone tras `isolcpus=`, `nohz_full=`, `cpuset`. Formato: `"2-5"` o `"2,4,6-9"` |
| **2. Cmdline** | `/proc/cmdline` | Parsea `isolcpus=` si sysfs no existe. Soporta keywords `domain`, `managed_irq`, `nohz`, `nohz_full` |
| **3. kernel_probe()** | `kernel.h` | Fallback si `kernel_info_t` define `isolated_cpus[]` + `isolated_cpu_count` |

> **Implementación:** `parse_isolcpus_list()` (líneas 432-494) maneja rangos, listas, keywords. Nunca bloquea: `fread()` O(µs).

### 9.3.3 Afinidad desde Configuración

`apply_affinity_from_config()` (líneas 568-613) aplica `config->enabled_cpus[]`:
- Intersecta con `sched_getaffinity(0)` → evita `EINVAL` en contenedores/cgroups
- Valida `cpu < CPU_SETSIZE`
- Emite `warning` por CPUs ignoradas
- Devuelve 0 si aplicó al menos una CPU

### 9.3.4 Calibración RDTSC y Macro `BENCH` (Micro-benchmarks)

Para modos `--mode frame`, `--mode crc`, `--mode aalid` (`bench_calibrate()` + macro `BENCH`):

1. **Calibración ns/ciclo** (líneas 344-362): mide RDTSC vs `CLOCK_MONOTONIC` (~10 ms), valida rango 0.3–0.5 ns/ciclo, fallback 1.0
2. **Overhead bucle vacío** (líneas 364-379, 416-427): mide `for(k<128) g_sink++` en 20 ms
3. **FIX crítico en macro `BENCH`**: resta `n_ * g_loop_cycles` (no una vez). Versión anterior inflaba resultados cuando `n_ >> 1`
4. **Ventana fija**: 80 ms (`BENCH_WINDOW_NS`) por operación
5. **Sumidero `volatile`** evita eliminación por compilador
6. **`now_ns()`** usa factor calibrado en x86_64; fallback `clock_gettime` en ARM

### 9.4 Criterios de Éxito

| Requisito | Criterio | Cómo se mide |
|-----------|----------|--------------|
| **Latencia** | p50 y p99.9 en misma década | `--mode latency`/`jitter` + `rtla` |
| **Picos > 10 µs** | < 1% de muestras | campo `latency_spikes` |
| **Throughput** | > 10 M eventos/s (1P+1C) | `--mode throughput --threads 2` |
| **Jitter** | σ < 1 µs | `--mode latency`/`jitter` |
| **CPU idle** | < 5% en reposo | `--mode stress` + `perf stat` |
| **Coste por trama** | Menor que transmisión | `--mode frame` |
| **CRC-32C** | Backend HW activo | `--mode crc` |

---

## 11. API Pública (ABI Estable)

### 11.1 Tipos Fundamentales

```c
typedef enum { SUCCESS=0, ERROR_INIT=-1, ERROR_MEMORY=-2, ..., ERROR_NOTFOUND=-14 } status_t;
typedef enum { 
    MODE_LATENCY, 
    MODE_THROUGHPUT, 
    MODE_JITTER, 
    MODE_STRESS, 
    MODE_WCET, 
    MODE_CRC, 
    MODE_FRAME, 
    MODE_AALID,
    MODE_IRQ_SMI, 
    MODE_AF_XDP, 
    MODE_HWACCEL,
    MODE_EVENTCOUNT 
} benchmark_mode_t;
typedef enum { PLATFORM_RPI4, PLATFORM_RPI5, PLATFORM_JETSON_NANO, PLATFORM_JETSON_ORIN, PLATFORM_INTEL_NUC, PLATFORM_ORANGE_PI5, PLATFORM_ROCK5B, PLATFORM_X86_64_RT, PLATFORM_GENERIC } platform_t;
typedef struct { uint64_t sequence; uint64_t timestamp_ns; uint32_t cpu_id; uint8_t data[56]; } CACHE_ALIGNED event_t;
typedef struct { 
    uint64_t total_events; 
    uint64_t wcet_ns; 
    uint64_t best_case_ns;
    uint64_t min_latency_ns;
    uint64_t max_latency_ns;
    uint64_t avg_latency_ns;
    uint64_t stddev_ns;
    uint64_t p50_ns;
    uint64_t p99_ns;
    uint64_t p999_ns;
    uint64_t latency_spikes; 
    double cpu_usage_percent;
    double cache_miss_rate;
    double memory_bandwidth_mbps;
} metrics_t;
typedef struct { 
    uint32_t enabled_cpus[MAX_CPUS]; 
    uint32_t num_cpus; 
    bool lock_memory; 
    bool use_hugepages_2mb; 
    bool use_numa_aware;
    bool strict_isolation; 
    bool use_deadline; 
    bool use_bounded_mpmc; 
    bool use_timerfd; 
    uint32_t rt_priority; 
    uint64_t deadline_runtime_ns; 
    uint64_t deadline_period_ns; 
    uint64_t cycle_period_ns; 
    uint64_t spin_guard_ns; 
    platform_t platform; 
} config_t;
typedef void* handle_t;
```

> **Nuevos modos en `benchmark_mode_t`** (línea 302): `MODE_CRC`, `MODE_FRAME`, `MODE_AALID`, `MODE_HWACCEL` (adicionales a los existentes). `MODE_IRQ_SMI` y `MODE_AF_XDP` definidos pero implementación pendiente. `MODE_EVENTCOUNT` para tests de eventcount.

### 11.2 Funciones API

| Función | Descripción |
|---------|-------------|
| `API status_t init(handle_t* handle, const config_t* config)` | Inicializa instancia (prefault, mlockall, workers, IRQ affinity) |
| `API status_t tuxwarp_shutdown(handle_t handle)` | Cierra instancia (eventfd stop, workers join, dma_latency unlock) |
| `API status_t event_publish(handle_t handle, const void* data, uint32_t size)` | **Camino caliente**: 0 malloc, 0 locks, 0 syscalls |
| `API status_t event_subscribe(handle_t handle, event_t* event, uint32_t timeout_us)` | Spin acotado + futex + TDMA |
| `API status_t benchmark_run(handle_t handle, benchmark_mode_t mode, uint32_t duration_sec, metrics_t* metrics)` | Ejecuta benchmark (1 hilo para latency/jitter/wcet) |
| `API status_t benchmark_run_ex(handle_t handle, benchmark_mode_t mode, uint32_t duration_sec, uint32_t threads, metrics_t* metrics)` | **Benchmark multi-hilo** con safeguards anti-freeze (RT throttling check, max safe threads, clock_nanosleep TIMER_ABSTIME, pthread_timedjoin_np, atomic running flag) |
| `API status_t metrics_report(const metrics_t* metrics)` | Imprime informe formateado |
| `API uint64_t get_cycles(void)` | RDTSC / CNTVCT_EL0 / CLOCK_MONOTONIC |
| `API uint64_t get_timestamp_ns(void)` | Reloj rápido (HAL calibrado) |
| `API platform_t detect_platform(void)` | Detección automática de plataforma |
| `API const char* abi_version_string(void)` | `"0.1.0"` |
| `API uint32_t abi_version(void)` | `0x000100` |

> **Nota:** `benchmark_run_ex()` (líneas 627-766 en `benchmark.c`) es la entrada principal para benchmarks multi-hilo con todas las protecciones anti-freeze. `benchmark_run()` es wrapper de compatibilidad que llama a `benchmark_run_ex()` con hilos por defecto.

---

## 12. Configuración de Compilación

### 12.1 Opciones CMake

| Opción | Default | Descripción |
|--------|---------|-------------|
| `-DCMAKE_BUILD_TYPE=Release` | `Release` | Optimización `-O3` |
| `-DTUXWARP_HWACCEL_MINIMAL=0` | `0` | Desactiva lectura sysfs/proc en init |
| `-DTUXWARP_RS_TILE=256` | `256` | Tile para FEC Reed-Solomon |
| `-DTUXWARP_RS_DECODE_VERIFY=1` | `1` | Verificación opcional en decode |
| `-DFORTIFY_SOURCE=3` | `3` | Protección de buffer |

### 12.2 Flags de Compilador

```bash
-Wall -Wextra -Werror -Wpedantic -fvisibility=hidden -march=native -mtune=native
-mllvm -x86-asm-syntax=intel -O3 -DNDEBUG -flto
```

### 12.3 Dependencias

- **Sistema**: Linux 6.12+ (PREEMPT_RT recomendado)
- **Hardware**: Little-endian, pthreads, CPU con CPUID (x86) o AUXV (ARM)
- **Herramientas**: GCC 16+, CMake 3.20+, ninja

---

## 13. Requisitos de Entorno de Ejecución

### 13.1 Kernel (Obligatorio para Latencia < 10 µs)

```bash
# cmdline
isolcpus=<núcleos> nohz_full=<núcleos> rcu_nocbs=<núcleos>
processor.max_cstate=1 intel_idle.max_cstate=0
rcu_nocb_poll
preempt=full
```

### 13.2 Aislamiento de CPU

```bash
# /sys/devices/system/cpu/isolated
# /proc/cmdline (fallback)
# kernel_isolcpus() en kernel.c
```

### 13.3 Permisos

- **CAP_SYS_ADMIN** para `/dev/cpu_dma_latency` (bloquear C-states)
- **CAP_NET_RAW** para sockets raw (EtherTux/EtherCAT)
- **CAP_SYS_TIME** para PHC timestamping (opcional)

---

## 14. Métricas de Rendimiento (Host de Referencia)

**AMD Ryzen 7 4800H (Zen 2), Linux 7.3.0-2-cachyos-rt-bore, GCC 16.2.1, Release `-O3` + LTO**

| Métrica | Valor | Comentario |
|---------|-------|------------|
| **Latencia media** | 23 ns | P50 = 25 ns, P99.9 = 50 ns |
| **Jitter (σ)** | 51 ns | Ultra-bajo |
| **WCET** | 16,9 µs | 4.1 ppm spikes |
| **Throughput 1P+1C** | 46,27 M eventos/s | Event count + ring SPSC |
| **CRC-32C SSE4.2** | 27.51 GB/s (552 B) | ×15.1 ganancia vs 1.82 GB/s anterior |
| **PDU 1464 B** | 87.4 ns | ×1.8 ganancia vs 160.3 ns anterior |
| **QoS admit** | 13.0 ns | ×1.3 ganancia vs 17.3 ns anterior |

---

## 15. Scripts de Automatización

### 15.1 Barrido de Latencia por Hilos

```bash
#!/bin/bash
OUTPUT="latency_results.csv"
echo "threads,min_ns,avg_ns,max_ns,stddev_ns,wcet_ns" > "$OUTPUT"
for threads in 1 2 4 8 16; do
    ./build/bench --mode latency --threads="$threads" --duration=30 \
        > "bench_latency_${threads}.txt"
    MIN=$(grep 'Min Latency' "bench_latency_${threads}.txt" | awk '{print $4}')
    AVG=$(grep 'Avg Latency' "bench_latency_${threads}.txt" | awk '{print $4}')
    MAX=$(grep 'Max Latency' "bench_latency_${threads}.txt" | awk '{print $4}')
    STD=$(grep 'StdDev'      "bench_latency_${threads}.txt" | awk '{print $3}')
    WCET=$(grep 'WCET'       "bench_latency_${threads}.txt" | awk '{print $3}')
    echo "${threads},${MIN},${AVG},${MAX},${STD},${WCET}" >> "$OUTPUT"
done
```

### 15.2 Perfil del Sistema

```bash
#!/bin/bash
echo "=== System Profile ==="
echo ""
echo "CPU:"
lscpu | grep -E "Model name|CPU\(s\)|Thread|Core|Socket"
echo ""
echo "Memory:"
free -h
echo ""
echo "Hugepages:"
grep -i huge /proc/meminfo
echo ""
echo "Kernel cmdline:"
cat /proc/cmdline
echo ""
echo "PREEMPT:"
zcat /proc/config.gz 2>/dev/null | grep -E "CONFIG_PREEMPT|CONFIG_PREEMPT_RT" || true
echo ""
echo "Kernel release:"
uname -r
echo ""
echo "HAL de libtuxwarp:"
./build/bench --mode crc --duration 1 | head -n 4
```

### 15.3 Reportes Automatizados (HTML)

```bash
#!/bin/bash
OUT="reports/$(date +%Y%m%d)"
mkdir -p "$OUT"

for mode in latency throughput jitter stress wcet frame crc aalid; do
    echo "Ejecutando $mode..."
    ./build/bench --mode="$mode" --duration=60 > "$OUT/$mode.txt" 2>&1
done

./build/bench --mode frame > "$OUT/frame.txt" 2>&1
ctest --test-dir build --output-on-failure > "$OUT/ctest.txt" 2>&1

{
  echo "<!DOCTYPE html><html><head><meta charset='utf-8'>"
  echo "<title>libtuxwarp Benchmark</title></head><body>"
  echo "<h1>libtuxwarp Benchmark — $(date)</h1>"
  for f in "$OUT"/*.txt; do
      echo "<h2>$(basename "$f")</h2><pre>"
      sed 's/&/\&amp;/g; s/</\&lt;/g; s/>/\&gt;/g' "$f"
      echo "</pre>"
  done
  echo "</body></html>"
} > "$OUT/index.html"
```

---

## 16. Roadmap — Optimizaciones I+D+i (2026-11-02)

| Optimización | Impacto |
|--------------|---------|
| **CRC adaptativo + Q32 multiplicación** | Latencia media 23 ns |
| **Event count + ring SPSC** | Throughput 1P+1C 46,27 M eventos/s |
| **División por recíproco + cache LAA** | WCET 16,9 µs |
| **CRC-32C SSE4.2 x4** | 27.51 GB/s (552 B) — ×15.1 vs anterior |
| **PDU 1464 B sin copia** | 87.4 ns — ×1.8 vs anterior |
| **QoS admit + caché LAA** | 13.0 ns — ×1.3 vs anterior |
| **Filtro destino MAC con caché LAA** | Reducción CPU en recepción multi-nodo |

---

## 17. Próximos Pasos

| # | Tarea | Estado | Detalle |
|---|-------|--------|---------|
| 1 | **Safeguards anti-freeze en benchmark** | ✅ **IMPLEMENTADO** | `benchmark_run_ex()`: RT throttling check, max safe threads, clock_nanosleep TIMER_ABSTIME, pthread_timedjoin_np, atomic running flag |
| 2 | **Detección CPUs aisladas tri-capa** | ✅ **IMPLEMENTADO** | Sysfs (`/sys/devices/system/cpu/isolated`) → Cmdline (`/proc/cmdline`) → `kernel_probe()` |
| 3 | **Calibración RDTSC + macro BENCH fix** | ✅ **IMPLEMENTADO** | `bench_calibrate()`: ns/ciclo validado, overhead bucle `n_ * g_loop_cycles`, ventana 80 ms |
| 4 | **Afinidad desde config** | ✅ **IMPLEMENTADO** | `apply_affinity_from_config()`: intersecta con `sched_getaffinity(0)`, valida CPU_SETSIZE |
| 5 | **Implementar funciones hwaccel en benchmark** | ⏳ **PENDIENTE** | `bench_hwaccel_*` en `src/hwaccel/hwaccel.c` (stub actual: `ERROR_NOTSUP`) |
| 6 | **AF_XDP zero-copy TX path** | ⏳ **PENDIENTE** | Modo `MODE_AF_XDP` definido, requiere kernel ≥ 5.8 + `CONFIG_XDP_SOCKETS` |
| 7 | **Detección SMI hardware** | ⏳ **PENDIENTE** | Modo `MODE_IRQ_SMI` definido, métrica: latencia > 100 µs sin carga |
| 8 | **Validar en plataformas SBC** | ⏳ **PENDIENTE** | Raspberry Pi 5, Orange Pi 5, Rock 5B, Jetson Nano/Orin |
| 9 | **Extender benchmarks a 2.5/10 Gbps** | ⏳ **PENDIENTE** | Perfiles de enlace con NICs compatibles |
| 10 | **Generar SDK v0.2.0** | ⏳ **PENDIENTE** | Nuevos símbolos, paquetes npm, CMake find-package actualizados |

---

> **Generado automáticamente** desde el código fuente de libtuxwarp (v0.1.0, ABI 0x000100)
> **Fecha**: 2026-11-18
> **Compilado con**: `-Wall -Wextra -Werror -Wpedantic -O3 -flto -march=native`
> **Actualizado con detalles de código fuente**: `src/benchmark/benchmark.c`, `src/core/*.c`, `src/hardware/*.c`, `src/integration/bridge.c`  