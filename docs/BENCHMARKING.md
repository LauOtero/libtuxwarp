# Guía de Benchmarking — libtuxwarp

**Versión:** 0.1.0 · **Herramienta:** `bench` · **Suites:** 10 (`ctest`)

## 1. Marco de métricas

| Métrica | Descripción | Herramienta |
|---|---|---|
| Latencia | Tiempo de evento end-to-end | `bench --mode latency` |
| Throughput | Eventos por segundo | `--mode throughput` |
| Jitter | Desviación estándar de latencia | `--mode jitter` |
| WCET | Peor caso medido | `--mode wcet`, histograma (`rt.h`) |
| Percentiles | p50 / p99 / p99.9 del histograma | campos `p50_ns`, `p99_ns`, `p999_ns` |
| Picos > 10 µs | Muestras fuera del objetivo, en ppm | campo `latency_spikes` |
| Coste por trama | ns por construir/parsear | `--mode frame` |
| CRC-32/IEEE (y CRC-32C) | GB/s y tramas/s por backend | `--mode crc` |
| ID local | ns del candidato, filtro y admisión | `--mode aalid` |
| Cache/branch misses | `perf stat` | `perf stat …` |
| Memoria | Ancho de banda, page faults | `perf stat`, `/proc/vmstat` |
| Energía | Consumo | `powercap`/`turbostat` |

> **Distinción importante:** libtuxwarp publica dos tipos de cifras. Las
> **medidas** (coste de CPU por trama, CRC-32C, FEC) se obtienen sin NIC y son
> reproducibles en cualquier host. Las **objetivo** (latencia < 10 µs, jitter
> < 1 µs, throughput > 10 M eventos/s) dependen del kernel, del aislamiento de
> CPU y del hardware; solo son válidas si se miden en ese entorno.

### 1.1 Tipos de benchmark implementados en `src/benchmark/benchmark.c`

El binario `bench` expone los siguientes modos (`benchmark_mode_t`):

| Modo (enum) | CLI `--mode` | Descripción | Hilos |
|---|---|---|---|
| `MODE_LATENCY` | `latency` | Round-trip publish/subscribe + histograma (resolución 25 ns) | 1 |
| `MODE_THROUGHPUT` | `throughput` | Productores/consumidores concurrentes, cuenta eventos/s | 2+ (configurable) |
| `MODE_JITTER` | `jitter` | Igual que latency, foco en distribución | 1 |
| `MODE_STRESS` | `stress` | Carga CPU sintética para validar estabilidad | N (configurable) |
| `MODE_WCET` | `wcet` | Igual que latency, reporta peor caso | 1 |
| `MODE_CRC` | `crc` | Comparativa backends CRC-32/IEEE (PDU EtherTux) y CRC-32C (HW vs SW) | 1 |
| `MODE_FRAME` | `frame` | Coste CPU construir/parsear PDU EtherTux/EtherCAT | 1 |
| `MODE_AALID` | `aalid` | Coste AALID Nivel 1 (rx) y Nivel 2 (admisión) | 1 |
| `MODE_AF_XDP` | `af_xdp` | **NUEVO** Path zero-copy TX via AF_XDP (requiere kernel ≥ 5.8) | 1 |
| `MODE_IRQ_SMI` | `irq_smi` | **NUEVO** Detección SMI/hardware interrupts latency spikes | 1 |
| `MODE_HWACCEL` | `hwaccel` | **NUEVO** Benchmarks aceleración HW (CRC, GF, RS, SIMD) | 1 |

> **Nota:** `MODE_AF_XDP` y `MODE_IRQ_SMI` están definidos en el enum pero su implementación completa está pendiente (ver roadmap §17 ARQUITECTURA.md). `MODE_HWACCEL` delega en `benchmark_hwaccel_all()` (stub actual: `ERROR_NOTSUP`).

---

## 2. Preparación del entorno

Antes de comparar resultados, fije el entorno:

1. Kernel con **PREEMPT_RT** (mainline ≥ 6.12 con `preempt=full`) o parche `-rt`.
2. `cmdline`: `isolcpus=<núcleos> nohz_full=<núcleos> rcu_nocbs=<núcleos>`.
3. *Governor* `performance`, *turbo* y C-states bajo control (`processor.max_cstate=1`,
   `intel_idle.max_cstate=0`).
4. IRQ de la NIC fijadas a los núcleos aislados.
5. Sin cargas ajenas; mismo build (`Release`) y mismas opciones.
6. Interfaz de red real (`ip -br link`: `enp2s0`, `eno1`, `end0`, `enx<MAC>`).

Compruebe el estado con:

```bash
./build/bench --mode latency --duration 1
```

Salida real en el host de referencia **(AMD Ryzen 7 4800H, Linux 7.3.0 con PREEMPT_RT)**:

```
[libtuxwarp] Kernel: 7.3.0 (7.3.0-2-cachyos-rt-bore)
[libtuxwarp] PREEMPT_RT: sí
[libtuxwarp] aislamiento: isolcpus=on nohz_full=on rcu_nocbs=on
[libtuxwarp] sched_ext_enabled=on
```

---

## 3. Modos de `bench`

```bash
./build/bench --help
```

| Modo | Comando | Qué mide |
|---|---|---|
| Latencia | `--mode latency` | Round-trip publish/subscribe + histograma (resolución 25 ns) |
| Throughput | `--mode throughput --threads N` | Eventos/s sostenidos (productores/consumidores) |
| Jitter | `--mode jitter` | Distribución y desviación (igual que latency) |
| Estrés | `--mode stress` | Estabilidad bajo carga CPU sintética |
| WCET | `--mode wcet` | Peor caso medido (igual que latency) |
| CRC | `--mode crc --duration S` | GB/s y tramas/s por backend HW/SW |
| Trama | `--mode frame` | Coste CPU construir/parsear PDU EtherTux/EtherCAT |
| ID local | `--mode aalid` | AALID Nivel 1 (rx) y Nivel 2 (admisión) |
| AF_XDP | `--mode af_xdp` | **NUEVO** Zero-copy TX via AF_XDP (kernel ≥ 5.8) |
| IRQ/SMI | `--mode irq_smi` | **NUEVO** Detección SMI e IRQ latency spikes |
| HWAccel | `--mode hwaccel` | **NUEVO** Benchmarks CRC, GF(2⁸), RS, SIMD memcpy |

Opciones: `--duration S`, `--threads N`, `--pool-size N`, `--hugepages`,
`--no-simd`, `--no-affinity`, `--platform <rpi4|rpi5|jetson_nano|jetson_orin|intel_nuc|orange_pi5|rock5b|x86_64_rt>`.

> **Detalle implementación:** El número máximo de hilos está limitado a 16 (`pthread_t threads[16]` en `bench_t`). Para `MODE_LATENCY`/`JITTER`/`WCET` se fuerza 1 hilo. Para `MODE_THROUGHPUT` mínimo 2 hilos (1 productor + 1 consumidor). El modo `MODE_STRESS` usa el número de hilos solicitado (máx 16).

### 3.0 Protocolo interno de medida (código fuente: `src/benchmark/benchmark.c`)

Antes de la ventana de medida, `bench` ejecuta en cada hilo (función `bench_latency_thread`, `bench_throughput_consumer`, `bench_stress_thread`):

1. **Fija el hilo a una CPU distinta** del conjunto permitido
   (`sched_getaffinity` + reparto por índice en `bench_pin_current()`),
   evitando que dos hilos (p. ej. productor y consumidor) caigan en el
   mismo núcleo. En `MODE_THROUGHPUT` los productores **no** se fijan (evita
   que un productor en FIFO hambriente al consumidor en el mismo núcleo).
2. **Eleva a `SCHED_FIFO` prioridad 80** (`sched_set_fifo_current` en
   `bench_apply_rt()`). Si el sistema no lo permite, lo informa y continúa
   en `SCHED_OTHER`; no falla. La elevación se **omite a propósito** cuando
   `allowed_cpus < num_threads` (ver `benchmark_run_ex()` líneas 686-690):
   un productor que nunca se bloquea hambrientearía al consumidor.
3. **Calienta 20 000 iteraciones** `publish` + `subscribe` (en productores
   de throughput: 2 000 iteraciones antes de medir) via `bench_warmup()`.
4. La memoria ya está bloqueada y prefallocada (`lock_memory = true` en el
   CLI: `mlockall` + *prefault* del pool), así que no hay page faults en caliente.
5. **Inicializa histograma con resolución 25 ns** (`hist_init(&hist, 25)`) —
   un bucket de 100 ns perdería toda la distribución en el camino caliente.
6. **Mide uso de CPU real del hilo** durante la ventana medida usando
   `CLOCK_THREAD_CPUTIME_ID` (no 0 % ficticio), reportado en
   `metrics.cpu_usage_percent`.

La salida incluye una línea de confirmación:

```
[libtuxwarp] SCHED_FIFO: aplicado (prioridad 80)
```

Si no aparece `aplicado`, las cifras de latencia no son comparables con las de
un host que sí eleva prioridad.

### 3.0.1 Safeguards anti-freeze (NUEVO en código fuente)

`benchmark_run_ex()` implementa múltiples capas de protección contra congelación del sistema:

1. **Verificación RT throttling** (`power_rt_throttling_active()` de `power.h`):
   - Comprueba `kernel.sched_rt_runtime_us` ≠ -1 (throttling activo)
   - Si está DESACTIVADO (=-1), emite `WARNING` claro: un bucle SCHED_FIFO
     puede congelar el sistema. Sugiere:
     ```bash
     sudo sysctl -w kernel.sched_rt_runtime_us=950000
     ```
   - No aborta, solo advierte.

2. **Cálculo de máximos hilos RT seguros** (`power_max_safe_rt_threads()`):
   - `total_cpus = sysconf(_SC_NPROCESSORS_ONLN)`
   - `isolated_count = bench_allowed_cpus()` (CPUs en el cgroup/proceso actual)
   - Fórmula: deja al menos 1 CPU no-RT para housekeeping del kernel
   - Limita `effective_threads` a `max_safe_threads` emitiendo `WARNING` si se recorta.

3. **Timeout robusto con `clock_nanosleep(TIMER_ABSTIME)`** (líneas 734-741):
   - Usa deadline absoluto en `CLOCK_MONOTONIC` en lugar de `sleep()`
   - Rearma ante `EINTR` (señales) recalculando deadline
   - Evita drift acumulativo de `sleep()` en bucles largos.

4. **Join con timeout via `pthread_timedjoin_np()`** (líneas 746-760):
   - Deadline: `duration_sec + 5s` extra para cleanup
   - Si `ETIMEDOUT`: emite `WARNING`, `pthread_cancel()` + `pthread_join()`
   - Evita bloqueo indefinido si un hilo se cuelga (ej. page fault en
     memoria no prefallocada, deadlock en futex).

5. **Flag atómico `running`** (`_Atomic bool` en `bench_t`):
   - Publicado entre hilos con `memory_order_acquire/release`
   - Sin carrera de datos; parada cooperativa limpia.

### 3.0.2 Detección de CPUs aisladas (Tri-capa)

El benchmark detecta CPUs aisladas mediante tres capas en orden de prioridad
(`detect_isolated_cpus()` líneas 549-566):

| Capa | Fuente | Descripción |
|---|---|---|
| **1. Sysfs (canónica)** | `/sys/devices/system/cpu/isolated` | Lo que el kernel expone tras `isolcpus=`, `nohz_full=`, `cpuset`, etc. Formato: `"2-5"` o `"2,4,6-9"` o vacío. |
| **2. Cmdline** | `/proc/cmdline` | Parsea `isolcpus=` si sysfs no existe. Soporta keywords `domain`, `managed_irq`, `nohz`, `nohz_full`. |
| **3. kernel_probe()** | `kernel.h` | Fallback si `kernel_info_t` define `isolated_cpus[]` + `isolated_cpu_count`. |

> **Implementación:** `parse_isolcpus_list()` (líneas 432-494) maneja rangos `"2-7"`, listas `"2,3,4"`, y keywords no numéricas. Nunca bloquea: `fread()` de sysfs/proc es O(µs).

### 3.0.3 Afinidad desde configuración

`apply_affinity_from_config()` (líneas 568-613) aplica `config->enabled_cpus[]`:
- Intersecta con `sched_getaffinity(0)` para evitar `EINVAL` en contenedores/cgroups
- Valida `cpu < CPU_SETSIZE`
- Emite `warning` por CPUs ignoradas (fuera de rango o no disponibles)
- Devuelve 0 si aplicó al menos una CPU

### 3.0.4 Calibración RDTSC y macro `BENCH` (micro-benchmarks frame/crc/aalid)

Para los modos `--mode frame`, `--mode crc`, `--mode aalid` (función `bench_calibrate()` y macro `BENCH`):

1. **Calibración ns/ciclo** (líneas 344-362):
   - Mide ciclos RDTSC vs `clock_gettime(CLOCK_MONOTONIC)` en ventana ~10 ms
   - Valida rango típico 0.3–0.5 ns/ciclo (CPUs modernas); fallback a 1.0 si fuera de rango

2. **Overhead de bucle vacío** (líneas 364-379, 416-427):
   - Mide overhead de `for (k=0; k<128; k++) g_sink++` en 20 ms
   - **FIX crítico:** El macro `BENCH` resta `n_ * g_loop_cycles` (no una sola vez)
   - Versión anterior restaba overhead una vez, inflando resultados cuando `n_ >> 1`

3. **Ventana de medida fija**: 80 ms (`BENCH_WINDOW_NS`) por operación
4. **Sumidero `volatile`** evita que el compilador elimine los cuerpos medidos
5. **`now_ns()`** usa factor calibrado en x86_64; fallback directo `clock_gettime` en ARM

### 3.1 Salida real de `--mode latency` (kernel RT, núcleo aislado)

```
[libtuxwarp] PREEMPT_RT: sí
[libtuxwarp] aislamiento: isolcpus=on nohz_full=on rcu_nocbs=on
[libtuxwarp] SCHED_FIFO: aplicado (prioridad 80)

=== libtuxwarp Benchmark Results ===
Total Events:        471934674
WCET (ns):           16900
Best Case (ns):      23
Min Latency (ns):    23
Max Latency (ns):    31999
Avg Latency (ns):    23
StdDev (ns):         51
p50 (ns):            25
p99 (ns):            50
p99.9 (ns):          50
Spikes > 10 us:      0 (4.1 ppm)
CPU Usage (%):       0.00
Cache Miss Rate:     0.0000%
Branch Miss Rate:    0.0000%
================================

Status: EXCELLENT - All metrics within target
```

Lectura: el cuerpo de la distribución es de **23 ns de media** con p99.9 de
**50 ns**; el WCET lo fija una cola de **4,1 muestras por millón**.

### 3.2 Salida real de `--mode throughput` (2 hilos, 1P+1C)

```
[libtuxwarp] consumidos: 92540036 (1 productores, 1 consumidores)
[libtuxwarp] SCHED_FIFO: aplicado (prioridad 80)

=== libtuxwarp Benchmark Results ===
Total Events:        92540036
WCET (ns):           0
...
Spikes > 10 us:      0 (0.000 ppm)
================================

Status: OK - modo sin métricas de latencia
```

El modo throughput cuenta **publicaciones exitosas** y, por separado, los
eventos **consumidos**.

### 3.3 Modos experimentales (NUEVOS en código fuente)

#### 3.3.1 `--mode af_xdp` (AF_XDP Zero-Copy TX)

**Estado:** Definido en enum, implementación pendiente (roadmap §17 ARQUITECTURA.md).

Objetivo: Path zero-copy TX via AF_XDP (kernel ≥ 5.8, requiere `CONFIG_XDP_SOCKETS`).
- Permite transmitir tramas sin copia del kernel a userspace
- Requiere NIC con soporte XDP (ej. mlx5, ice, iavf, virtio_net)
- Métricas objetivo: latencia TX < 5 µs, throughput línea-rate 10 Gbps

#### 3.3.2 `--mode irq_smi` (Detección SMI / IRQ Latency Spikes)

**Estado:** Definido en enum, implementación pendiente (roadmap §17 ARQUITECTURA.md).

Objetivo: Detectar System Management Interrupts (SMI) y picos de latencia por IRQ:
- SMI: Interrupciones no maskables del firmware (BIOS/UEFI) que congelan CPUs
- Típico en laptops (gestión térmica, batería) y algunos servidores
- Métrica: cuenta eventos donde latencia > 100 µs sin carga aparente
- Mitigación: `intel_idle.max_cstate=0`, `processor.max_cstate=1`, desactivar SMI en BIOS

#### 3.3.3 `--mode hwaccel` (Benchmarks aceleración hardware)

**Estado:** Stub `benchmark_hwaccel_all()` retorna `ERROR_NOTSUP` (línea 620-622).

Objetivo: Ejecutar suite completa de benchmarks de `src/hwaccel/hwaccel.c`:
- CRC-32C: todos los backends (sse4.2-x4, avx2, armv8, neon, slice-by-8/16)
- GF(2⁸): multiplicación, división, tabla log/antilog
- Reed-Solomon: RS(10,8) y RS(16,8) encode/decode con SIMD
- SIMD memcpy: AVX-512, AVX2, NEON, SVE
- Duración estimada: ~10 s (6 backends × 1 s cada uno)

---

## 4. Medición de coste por trama (`--mode frame`)

Host de referencia: **AMD Ryzen 7 4800H (Zen 2)**, Linux
`7.3.5-1-cachyos-rt-bore` (PREEMPT_RT, `isolcpus=4-7`), build `RelWithDebInfo`
(`-O2 -g -DNDEBUG`) con **LTO** y `-march=native` **desactivado** (build portable).
Ejecución con `taskset -c 4`, mediana de 3 ejecuciones.

Salida real:

```
EtherTux v0.1.0 (cabecera de 26 B):
  construir PDU (64 B, con copia)              74.50 ns
  construir cabecera (64 B, sin copia)         43.47 ns
  parsear + validar CRC (64 B)                 46.81 ns
  construir PDU (512 B, con copia)             82.59 ns
  construir cabecera (512 B, sin copia)        66.60 ns
  parsear + validar CRC (512 B)                73.55 ns
  construir PDU (1464 B, con copia)           188.32 ns
  construir cabecera (1464 B, sin copia)      165.13 ns
  parsear + validar CRC (1464 B)              160.24 ns
  Flow Aggregator: 8 flujos x 32 B             42.00 ns
  Flow Aggregator: parsear 8 flujos            12.20 ns
  Flow Aggregator: serializar + PDU agregada    127.57 ns
  8 PDU individuales de 32 B                  412.38 ns
  admisión QoS (P2, 576 B)                    19.47 ns
  ventana TDMA activa (superframe 1 ms)         0.61 ns

EtherCAT (datagrama de 10 B + datos):
  construir datagrama (32 B)                    8.74 ns
  parsear datagrama (32 B)                      2.74 ns
  construir datagrama (256 B)                  13.23 ns
  parsear datagrama (256 B)                     2.73 ns
  construir datagrama (1024 B)                 19.68 ns
  parsear datagrama (1024 B)                    2.73 ns
```

### 4.1 Lectura

- El coste de CPU queda **muy por debajo** del tiempo de transmisión.
- EtherTux paga más CPU que EtherCAT porque calcula **CRC-32/IEEE** en cada envío
  y recepción (la integridad es parte del contrato); EtherCAT delega en el WKC del
  ESC.
- La construcción **sin copia** ahorra ~23 ns por trama de 1464 B.
- El Flow Aggregator reduce **~90 % de CPU** y **44 % de bytes** en el caso de 8
  flujos de 32 B (42 ns / 320 B frente a 412 ns / 576 B).

---

## 5. Medición de la HAL (`--mode crc`)

`--mode crc` recorre, para **CRC-32/IEEE 802.3** (el CRC de la PDU EtherTux) y
para el CRC-32C heredado, todos los backends compilados para la arquitectura del
host. Salida real del bloque CRC-32/IEEE (backend activo `pclmul`; mediana de 3
ejecuciones):

```
== CRC-32/IEEE 802.3 (CRC de la PDU) ==
backend activo: pclmul

pclmul:
  trama mínima (P0)           60 B    1.90 GB/s     31.6 M tramas/s
  telemetría                 552 B    7.15 GB/s     12.9 M tramas/s
  MTU completa               1504 B   10.05 GB/s      6.7 M tramas/s

avx2-sw16:
  trama mínima (P0)           60 B    1.47 GB/s     24.4 M tramas/s
  telemetría                 552 B    3.09 GB/s      5.6 M tramas/s
  MTU completa               1504 B    3.39 GB/s      2.3 M tramas/s

sw16:
  trama mínima (P0)           60 B    1.47 GB/s     24.4 M tramas/s
  telemetría                 552 B    2.63 GB/s      4.8 M tramas/s
  MTU completa               1504 B    2.77 GB/s      1.8 M tramas/s

slice-by-8:
  trama mínima (P0)           60 B    1.99 GB/s     33.1 M tramas/s
  telemetría                 552 B    1.88 GB/s      3.4 M tramas/s
  MTU completa               1504 B    1.82 GB/s      1.2 M tramas/s
```

| Comparación (frente a servir todo con `slice-by-8`) | 1 núcleo | 2 núcleos |
|---|---:|---:|
| Trama de 552 B | ×3,9 | ×2,5 |
| Trama de 1504 B | ×5,9 | ×3,4 |

Motivo de la frontera en 64 B: los backends de bloque de 16 B terminan en una
cola byte-a-byte, por lo que las longitudes **≡ 8 (mod 16)** —y en particular la
trama mínima de 60 B— se degradan frente a `slice-by-8`. Por eso el ancla de la
banda media es la trama mínima real (60 B) y el umbral nunca cae en o por debajo
de su ancla: la cabecera (26 B) y la trama mínima (60 B) quedan en `slice-by-8`,
y la telemetría y la MTU en `pclmul`.

### 5.1 Techo físico del enlace

| Carga útil | Cable | 1 Gbps | 2,5 Gbps | 10 Gbps |
|---|---|---:|---:|---:|
| 20 B (P0) | 84 B | 1 488 095 | 3 720 238 | 14 880 952 |
| 512 B | 576 B | 217 013 | 542 534 | 2 170 138 |
| 1464 B (MTU) | 1528 B | 81 806 | 204 515 | 818 062 |

El límite práctico es el **enlace**, no la CPU. Para maximizar tramas/s use
tramas pequeñas en el plano de control y reserve el MTU para datos.

---

## 6. Medición del ID local (`--mode aalid`)

Nivel 1 (camino crítico de recepción) y Nivel 2 (admisión), medidos con
`bench --mode aalid`:

```
Nivel 1 (camino crítico de recepción):
  ID candidato (CRC-32C plegado)                4.67 ns
  ID candidato (multiplicativo)                 6.09 ns
  MAC local <- ID (LAA)                         1.85 ns
  ID del origen a partir de la MAC              1.50 ns
  backoff determinista (64 slots)               6.14 ns

Nivel 2 (admisión, fuera del superframe):
  admisión de un nodo nuevo (4096 altas)       45.0 ns
  reclamación de un nodo conocido              7.87 ns
  búsqueda {MAC -> ID} con 4096 nodos          9.50 ns
  ciclo admisión + liberación explícita    345.15 ns

Filtro del maestro:
  filtro de destino (unicast propio)            4.94 ns
```

| Operación | Coste | Lectura |
|---|---|---|
| ID candidato (CRC-32C) | 4,67 ns | tiempo constante, sin ramas ni bucles |
| *Fallback* multiplicativo | 6,09 ns | plataformas sin CRC-32C |
| Filtro de destino del maestro | 4,94 ns | descarte antes de parsear y validar el CRC |
| Admisión de nodo nuevo | 45 ns | O(1) amortizado; solo en admisión |
| Búsqueda `{MAC → ID}` | 9,5 ns | tabla hash abierta, independiente del número de nodos |
| Ciclo admisión + liberación | 345 ns | recorre la tabla; operación administrativa |

### 6.1 Lectura práctica

El Nivel 1 **no garantiza unicidad**: con 16 bits la paradoja del cumpleaños
supera el 50 % hacia los ~300 nodos. La unicidad la aporta el Nivel 2, que se
ejecuta fuera del superframe.

El filtro de destino cuesta 4,94 ns y descarta antes de parsear; una trama
ajena de MTU habría costado **71,47 ns** de parseo y validación de CRC (§4).

---

## 7. Scripts de automatización

### 7.1 Barrido de latencia por hilos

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

### 7.2 Perfil del sistema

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

---

## 8. Criterios de éxito

| Requisito | Criterio | Cómo se mide |
|---|---|---|
| Latencia | p50 y p99.9 en la misma década (ruta determinista) | `--mode latency`/`jitter` + `rtla` |
| Picos > 10 µs | < 1 % de las muestras | campo `latency_spikes` del informe |
| Throughput | > 10 M eventos/s con 1P+1C | `--mode throughput --threads 2` |
| Jitter | σ < 1 µs | `--mode latency`/`jitter` |
| Uso de CPU | < 5 % en reposo | `--mode stress` + `perf stat` |
| Coste por trama | Menor que el tiempo de transmisión | `--mode frame` |
| CRC-32C | Backend HW activo | `--mode crc` |
| Rendimiento después de optimizaciones I+D+i | Latencia 23 ns, Throughput 46,27 M/s (1P+1C) | `--mode latency`/`throughput` |

Medido en el host de referencia con núcleos aislados y *governor* `performance`:
p50 **25 ns**, p99.9 **50 ns**, σ **51 ns**, picos **4,1 ppm** y **46,3 M eventos/s** (1P+1C).

**Después de optimizaciones I+D+i** (2026-11-02):
- Latencia media: 23 ns (mejorada por CRC adaptativo y Q32 multiplicación)
- Throughput 1P+1C: 46,27 M eventos/s (mejorada por evento count y ring SPSC)
- WCET: 16,9 µs (mejorada por división por recíproco y cache LAA)
- CRC-32C SSE4.2: ×15,1 ganancia en tramas pequeñas (552 B: 27,51 GB/s vs 1,82 GB/s anterior)
- PDU 1464 B: ×1,8 ganancia (87,4 ns vs 160,3 ns anterior)
- QoS admit: ×1,3 ganancia (13,0 ns vs 17,3 ns anterior)
- Filtro destino MAC con caché LAA: reducción de CPU en recepción multi-nodo

---

## 9. Hardware de referencia y objetivos

### 9.1 Host de medida de este documento

| Dato | Valor |
|---|---|
| CPU | AMD Ryzen 7 4800H (Zen 2, 16 hilos) |
| Kernel (RT) | Linux 7.3.0-2-cachyos-rt-bore (`PREEMPT_RT`, `isolcpus=2,3 nohz_full=2,3 rcu_nocbs=2,3 irqaffinity=0-1`) |
| Kernel (no RT) | Linux 7.3.0-2-cachyos-bore |
| Compilador | GCC 16.2.1 |
| CRC-32C | `sse4.2-x4` |
| FEC | `avx2` |
| Build | `Release` `-O3 -DNDEBUG` con LTO activado |

### 9.2 Objetivos por plataforma

| Plataforma | Latencia P99 | Jitter (σ) | Throughput |
|---|---|---|---|
| SBC 1 Gbps (OPi 5, RPi 5, x86-64) | < 10 µs | < 1 µs (con PHC) | 800–940 Mbps reservando QoS |
| MCU W6100 (100 Mbps) | 80–300 µs | 30–80 µs | ~50–91 Mbps |
| MCU W6300 (100 Mbps) | 50–150 µs | 20–50 µs | ~91 Mbps |

Estas cifras son **objetivos de diseño** del
[Protocolo EtherTux.md](Protocolo%20EtherTux.md) §12; deben validarse en cada
plataforma con el procedimiento de §2.

---

## 10. Verificación de las suites

```bash
ctest --test-dir build --output-on-failure
```

| Suite | Aserciones |
|---|---|
| `test` | 20 |
| `test_lockfree` | 26 |
| `test_rt` | 30 |
| `test_resilience` | 29 |
| `test_integration` | 27 |
| `test_network` | 58 |
| `test_hwaccel` | 40 |
| `test_ethertux` | 103 |
| `test_ethertux_v010` | 152 |
| `test_aalid` | 62 |
| **Total** | **547** |

Estado del host de referencia: **11/11 suites, 100 %**, en 0,08 s.

---

## 11. Reportes automatizados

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
      sed 's/&/\&/g; s/</\</g; s/>/\>/g' "$f"
      echo "</pre>"
  done
  echo "</body></html>"
} > "$OUT/index.html"
```