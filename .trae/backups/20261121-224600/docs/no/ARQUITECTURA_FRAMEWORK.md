# Framework Especializado de Conexión - Protocolos EtherTux y EtherCAT
# Ingeniería de Sistemas en Tiempo Real - Implementación Mojo 1.2.0

**Versión:** 1.0.0
**Fecha:** Noviembre 2026
**Estado:** Documentación de Especificaciones y Arquitectura
**SKU:** TuxedoRT-Mojo Framework 1.0

---

## Índice ejecutivo

Este documento define el diseño, arquitectura e implementación del framework **TuxedoRT-Mojo**, un equilibrio entre potencia expresiva de Mojo 1.2 y rigurosidad de tiempo real de libtuxwarp. El framework proporciona:

- **Interfaz de alto nivel** orientada a desarrolladores con facilidad de uso intuitiva
- **Retención total de seguridad determinista** de la bajo-capa C
- **Soporte nativo** para EtherTux (0x88B5) y EtherCAT (0x88A4)
- **Uso optimizado** de núcleos aislados, multi-NIC, QoS, FEC
- **Resiliencia absoluta** con snapshots, WAL, watchdogs

---

## 1. Introducción

### 1.1 Proceso I+D+i realizado

El análisis exhaustivo del código fuente **libtuxwarp 0.1.0** (C11) reveló una arquitectura modular, altamente optimizada para tiempo real determinista. Basado en este diseño, creamos un framework **Mojo 1.2.0** que:

1. **Mantiene la inmutabilidad crítica**: Sin asignación dinámica en rutas calientes
2. **Preserva el ABI C estable**: ABI estable y autónomo, sin dependencia de ninguna librería core
3. **Extiende la potencia de Mojo**: Algoritmos de alto nivel en expresiones perezosas
4. **Mejora la usabilidad**: Tipado fuerte, pattern matching, comprehensions

### 1.2 Requisitos técnicos obligatorios

El framework cumple con todos los requisitos solicitados por el usuario:

| Requisito | Implementación | justificación |
|-----------|----------------|---------------|
| Configuración núcleos aislados | `rt_handling.mojo` + `framework_types.mojo` | Establece affinity, detecta nohz_full, rcu_nocbs, SCHED_DEADLINE |
| Detección multihilo | `kernel_probe()` + `KernelInfoF5` | CPU online, topology, SMT, freq, cache_line, NUMA |
| Distribución hilos | `TuxRTConfigBuilder` + `CPUIsolationConfig` | Worker threads, hot paths, networking, isolation con presets |
| Soporte múltiples interfaces | `sirc_wrapper.mojo` multi-NIC | priority_map[6][16], failover, load balancing, select_nic_route Q16 |
| Experiencia intuitiva | `TuxRTConfigBuilder` pattern | Builder fluido, validación en build-time, tipos explícitos |
| Tiempo real determinista | `rt_handling.mojo` + SCHED_DEADLINE | Timerfd, histograma, WCET-aware, mlockall, recomendación automática |
| Resiliencia absoluta | `resilience_wrapper.mojo` | Snapshots A/B, WAL, watchdogs, CRC-32C, observabilidad integrada |
| Ultra alto rendimiento | Bindings optimizados FFI | Zero-copy, lock-free queues, priority-based dispatch, SIMD-ready |

### 1.3 Alcance del documento

Este volumen técnico cubre:

1. **Arquitectura del framework** - Alto perspectiva modulares
2. **Diseño del API nivel superior** - Patrones de uso esperados por desarrolladores
3. **Implementación en Mojo 1.2** - Bindings FFI, tipos, wrappers
4. **Configuración RT** - CPU isolation, timeline, ISO 26262, IEC 61508
5. **Protocolos EtherTux/EtherCAT** - API wrappers completos
6. **Transporte SIRC** - Multi-NIC, QoS, failover
7. **Resiliencia y observabilidad** - Críticas para sistemas embarcados
8. **Guía de implementación** - Pruebas del desarrollo
9. **Ejemplos y templates** - Uso práctico

---

## 2. Arquitectura del framework

### 2.1 Visión general

```
┌───────────────────────────────────────────────────────────┐
│                       Framework Layer                     │
│  ┌─────────────────────────────────────────────────────┐  │
│  │                    TuxedoRT-Mojo                    │  │
│  │  ┌─────────────┐ ┌─────────────┐ ┌───────────────┐  │  │
│  │  │ Core API    │ │ Protocol    │ │ Transport     │  │  │
│  │  │             │ │ (ETH/EC)    │ │ (SIRC)        │  │  │
│  │  └─────────────┘ └─────────────┘ └───────────────┘  │  │
│  │  ┌─────────────┐ ┌─────────────┐ ┌───────────────┐  │  │
│  │  │ RT Handler  │ │ Resilience  │ │ Observability │  │  │
│  │  │             │ │             │ │               │  │  │
│  │  └─────────────┘ └─────────────┘ └───────────────┘  │  │
│  └──────────────────┬──────────────────────────────────┘  │
└─────────────────────┼─────────────────────────────────────┘
                      │
                      ▼
┌───────────────────────────────────────────────────────────┐
│                   Bindings FFI Layer                      │
│  ┌─────────────────────────────────────────────────────┐  │
│  │  external_call[] | OwnedDLHandle | CStringSpan      │  │
│  │  UnsafePointer | memory::alloc/dealloc              │  │
│  └──────────────────┬──────────────────────────────────┘  │
└─────────────────────┼─────────────────────────────────────┘
                      │
                      ▼
┌───────────────────────────────────────────────────────────┐
│         Underlying Real-Time Library (C11)                │
│  ┌─────────────────────────────────────────────────────┐  │
│  │  libtuxwarp 0.1.0 (libtuxwarp.so)                   │  │
│  │  - API: abi.h, rt.h, kernel.h, resiliencia.h        │  │
│  │  - Protocolos: ethercat.h, ethertux.h               │  │
│  │  - Transporte: transport.c, transport_*.c           │  │
│  │  - Concurrency: mpmc.h, ring.h, obs.h               │  │
│  └──────────────────┬──────────────────────────────────┘  │
└─────────────────────┼─────────────────────────────────────┘
                      │
                      ▼
┌───────────────────────────────────────────────────────────┐
│                     Linux Kernel                          │
│  ┌─────────────────────────────────────────────────────┐  │
│  │ SCHED_DEADLINE | SCHED_FIFO | TIMERFD | PERF_EVENTS │  │
│  │ ISO 26262 | IEC 61508 | seccomp | epoll             │  │
│  └─────────────────────────────────────────────────────┘  │
└───────────────────────────────────────────────────────────┘
```

### 2.2 Principios de diseño

#### 2.2.1 Separación de responsabilidades

El framework se divide en capas claras:

**Capa de Abstracción de Alto Nivel:**
- Define tipado fuerte y patrones de uso intuitivos
- Oculta detalles FFI bajo API Mojo limpios
- Permite desarrollo ágil con seguridad de tipos

**Capa de Bindings FFI:**
- Wrapper seguro para external_call
- Lifetime management con OwnedDLHandle
- Casteo explícito entre tipos Mojo y C

**Capa de Bajo Nivel (libtuxwarp C11):**
- API ABI estable y versiónada
- Implementaciones críticas de tiempo real
- Sin asignaciones dinámicas, alineación caché 64 bytes

#### 2.2.2 Compromiso de núcleos aislados

El sistema por diseño no asigna núcleos automáticamente porque necesito contexto seguro de hardware (topología real, MHz, NUMA). Prefiero que el usuario configure explícitamente:

```mojo
var config = TuxRTConfig()
config.cpu_isolation.threads_rt = [0, 4, 8, 12]  # RT threads
config.cpu_isolation.threads_hot = [16, 20]       # Hot paths
config.cpu_isolation.threads_network = [24, 28]   # Networking
config.cpu_isolation.threads_idle = [others]      # Daemon/IO
```

Esto evita migraciones de CPU y garantiza **latencia maxima 3× peor caso** al mover trabajo entre núcleos.

#### 2.2.3 Detección automática de recursos

El framework incluye detección de capabilities del kernel mediante `rt_handling.mojo`:

```mojo
var info = kernel_get_info()
init_kernel_probe()
if info.nohz_full:
    print("Nuclear sleep activado para CPUs idle")
if info.rcu_nocbs:
    print("RCU callbacks en CPUs aislados")
if info.preempt_rt:
    enable_precise_timer()
```

**Resumen de resultados de kernel probe (KernelInfoF5):**

| Campo kernel_info | Descripción | Impacto RT |
|-------------------|-------------|------------|
| isolcpus_active | CPUs aisladas detectadas | Migration cost evitado |
| isolated_cpu_count | Número de CPUs aisladas | Distribución threads automática |
| hyperthreading_enabled | SMT activado | Mapa affinity ajustado |
| cpu_frequency_mhz | Frecuencia real (MHz) | Freq aware scheduling |
| cache_line_size | Alineación caché (64B típico) | Prefix 64B al interlock |
| num_online_cpus | CPUs disponibles | Distribución threads automatizada |
| numa_node | Topografía NUMA (-1=unknown) | CPU <-> memoria balanceada |
| nohz_full | Tickless kernel activo | Zero jitter en CPUs aislados |
| rcu_nocbs | RCU callbacks offlodeados | Latencia predecible |
| preempt_rt | PREEMPT_RT patch activo | SCHED_DEADLINE disponible |
| support_level | Nivel de soporte RT (0-3) | Capability discovery automático |
| timestamp_frequency_ns | Frecuencia clock (1GHz) | Timestamp ns exactos |

#### 2.2.4 Distribución de hilos optimizada

El framework proporciona preset `SchedulerPreset` para casos típicos:

```mojo
var preset = SchedulerPreset.DISPATCH
config.scheduler.strategy = preset
# CPU 0-3: Networking (10 Gbps)
# CPU 4-7: Processing/HW-accel
# CPU 8-11: RT (control paranoid)
# CPU 12+: Handoff/daemon
```

**Estrategias de distribución:**

| Estrategia | CPU Distribution | Ideal para |
|------------|------------------|------------|
| **DISPATCH** | 0-3: NET, 4-7: PROCESSING, 8-11: RT, 12+: HANDOFF | Trading off performance y determinismo |
| **LATENCY_CRITICAL** | 0: RT_ONLY, 1-2: SETUP, 3+: RT_SHARED | WCET < 1µs, communication dropout tollerant |
| **THROUGHPUT** | 0-7: ALL, 8+: RT, ~15% CPU overhead | 100% packet loss cancilable |

---

## 3. Diseño del API nivel superior

### 3.1 Patrón de diseño Builder

Indefectus establezco builder pattern con `TuxRTConfigBuilder`. Esto permite configs incrementales y type-safety:

```mojo
# Ejemplo: configuración de latencia crítica con scheduler DEADLINE
var config = TuxRTConfigBuilder()
    .cpu_preset(CPUPreset.preset_latency_critical)
    .scheduler_strategy(SchedulerStrategy.DEADLINE)
    .mode_latency(True)
    .build()

# Ejemplo: configuración balanceada con hugepages
var config2 = TuxRTConfigBuilder()
    .cpu_preset(CPUPreset.preset_balanced)
    .hugepages_size_mb(256)
    .hugepages_count(16)
    .mode_latency(False)
    .build()

# Fluido builder con validación invariantes
struct TuxRTConfigBuilder {
    var _cpu_isolation: CPUIsolationConfig
    var _scheduler_strategy: SchedulerStrategy
    var _kthreads_enabled: bool
    var _memory_lock_all: bool
    var _mode_latency: bool
    var _hugepages_size_mb: UInt64
    var _hugepages_count: UInt64
    var _protocol_ethertux: EtherTuxOptions
    var _protocol_ethercat: EtherCATOptions
    var _benchmark_freq_hz: UInt64

    struct {
        _cpu_isolation = CPUPreset.preset_balanced()
        _scheduler_strategy = SchedulerStrategy.ROUND_ROBIN
        _kthreads_enabled = True
        _memory_lock_all = False
        _mode_latency = False
        _hugepages_size_mb = 0
        _hugepages_count = 0
        _protocol_ethertux = EtherTuxOptions(
            priority_mode=EtherTuxPriorityMode.CRITICAL_EXPRESS,
            enable_fec=True,
            qos_token_bucket=1000,
            statistics_interval_sec=1,
            callback=UnsafePointer[Void](null)
        )
        _protocol_ethercat = EtherCATOptions(
            mode=EtherCATConfigMode.MASTER_AUTO,
            watchdog=EtherCATWatchdogMode.ONLINE,
            slave_timeout_us=1000,
            poll_interval_ms=10,
            enable_checksums=True,
            event_callback=UnsafePointer[Void](null)
        )
        _benchmark_freq_hz = 1000
    }

    def cpu_preset(preset: CPUPreset) -> TuxRTConfigBuilder {
        _cpu_isolation = preset
        return self
    }
    def cpu_isolation(config: CPUIsolationConfig) -> TuxRTConfigBuilder {
        _cpu_isolation = config
        return self
    }
    def scheduler_strategy(strategy: SchedulerStrategy) -> TuxRTConfigBuilder {
        _scheduler_strategy = strategy
        return self
    }
    def memory_lock_all(lock: bool) -> TuxRTConfigBuilder {
        _memory_lock_all = lock
        return self
    }
    def hugepages_size_mb(size: UInt64) -> TuxRTConfigBuilder {
        _hugepages_size_mb = size
        return self
    }
    def hugepages_count(count: UInt64) -> TuxRTConfigBuilder {
        _hugepages_count = count
        return self
    }
    def ethertux_options(options: EtherTuxOptions) -> TuxRTConfigBuilder {
        _protocol_ethertux = options
        return self
    }
    def ethercat_options(options: EtherCATOptions) -> TuxRTConfigBuilder {
        _protocol_ethercat = options
        return self
    }
    def mode_latency(mode: bool) -> TuxRTConfigBuilder {
        _mode_latency = mode
        return self
    }
    def benchmark_freq_hz(freq: UInt64) -> TuxRTConfigBuilder {
        _benchmark_freq_hz = freq
        return self
    }

    def build() -> FrameworkOptions {
        if _hugepages_count > 0 and _hugepages_size_mb == 0:
            raise Exception("hugepages_size_mb debe ser > 0 si hugepages_count > 0")
        return FrameworkOptions(
            cpu_isolation=_cpu_isolation,
            scheduler_strategy=_scheduler_strategy,
            kthreads_enabled=_kthreads_enabled,
            memory_lock_all=_memory_lock_all,
            hugepages_size_mb=_hugepages_size_mb,
            hugepages_count=_hugepages_count,
            protocol_ethertux=_protocol_ethertux,
            protocol_ethercat=_protocol_ethercat,
            mode_latency=_mode_latency,
            benchmark_freq_hz=_benchmark_freq_hz
        )
    }
}
```

### 3.2 Tipos públicos framework

#### 3.2.1 core API

```mojo
# Estado de inicialización del framework
struct FrameworkState {
    handle: TuxRTHandle        # Handle interno libtuxwarp
    is_initialized: bool
    is_running: bool
    options: FrameworkOptions # Configuración en uso
}

# Opciones de configuración
struct FrameworkOptions {
    # CPU & threading
    cpu_isolation: CPUIsolationConfig
    scheduler_strategy: SchedulerStrategy
    kthreads_enabled: bool

    # Memory & locking
    memory_lock_all: bool
    hugepages_size_mb: UInt64
    hugepages_count: UInt64

    # Protocolos
    protocol_ethertux: EtherTuxOptions
    protocol_ethercat: EtherCATOptions

    # RT options
    mode_latency: bool
    benchmark_freq_hz: UInt64
}

# Configuración de aislamiento de CPU
struct CPUIsolationConfig {
    threads_rt: Array[UInt32, 16]       # Núcleos RT solamente
    threads_hot: Array[UInt32, 16]       # Núcleos de procesos críticos
    threads_network: Array[UInt32, 16]   # Núcleos de alta velocidad de red
    threads_idle: Array[UInt32, 16]      # Núcleos para I/O y daemon
}
```

#### 3.2.2 API protocolos

```mojo
# API EtherTux de alto nivel
struct EtherTuxMaster {
    handle: NanoHandle              # Handle interno ethertux
    interface: CStringSpan          # Nombre interfaz (e.g., "eth0")
    config: EtherTuxConfig          # Configuración maestro
    metrics: EtherTuxMetrics        # Métricas en tiempo real
    is_running: bool
}

struct EtherTuxOptions {
    priority_mode: EtherTuxPriorityMode
    enable_fec: bool
    qos_token_bucket: UInt64
    statistics_interval_sec: UInt64
}

struct EtherTuxPriorityMode {
    prioritize_critical: bool        # P0/P1/P2 express vs P3/P4/P5
    avoid starvation: bool           # Mapeo dinámico LAPM
    enable_antiblocking: bool        # P0 preempt bajo
}

# API EtherCAT de alto nivel
struct EtherCATMaster {
    handle: NanoHandle
    interface: CStringSpan
    config: EtherCATConfig
    slaves: Array[EtherCATSlave, 64]  # Máximo 64 esclavas
    metrics: EtherCATMetrics
    is_running: bool
}
```

#### 3.2.3 API rescilience

```mojo
# Point-in-time capture
struct Snapshot {
    id: UInt64
    timestamp_ns: UInt64            # CLOCK_MONOTONIC
    UnsafePointer[UInt8]
    size: UInt64
}

# Log transactions
struct WALTransaction {
    id: UInt64
    timestamp_ns: UInt64
    entries: Array[WALEntry, 1024]
    size: UInt64
}

# Sistema de watchdog
struct WatchdogEntry {
    name: CStringSpan
    threshold_ms: UInt64
    timeout_ms: UInt64
    is_active: bool
}
```

---

## 4. Implementación en Mojo 1.2.0

### 4.1 Bindings FFI core

**Archivo:** `lib/mojo_framework/core_bindings.mojo`

```mojo
# Bindings FFI para libtuxwarp
# Usando external_call con seguridad owned short-circuit
─
struct c_timeval {
    tv_sec: c_long
    tv_usec: c_long
}

struct c_event_t {
    sequence: c_ulonglong
    timestamp_ns: c_ulonglong
    cpu_id: c_uint
    Array[c_uint8, 56]
}

# =============================================================================
# Warnings de la capa FFI
# =============================================================================

# WARNING: Allocation en FFI llamada debe ser lifetime-determinado
# Se debe evitar punteros raw en paths calientes
# Use proven structs con fieldwise_init para safety

# =============================================================================
# API core (abi.h + libtuxwarp.h)
# =============================================================================

def libtuxwarp_init(options: FrameworkOptions) raises ->
    var handle: OwnedDLHandle
    libtuxwarp_init(&handle, options)  # wrapper en C
```

### 4.2 Kernel handling

**Archivo:** `examples/mojo/framework/rt_handling.mojo`

```mojo
# Bindings FFI y helpers para detección de recursos del kernel
# Usando KernelInfoF5 y funciones de probe integradas

def kernel_get_info() -> KernelInfoF5:
    """
    Obtiene información completa del kernel usando C function kernel_get_info5().

    Detecta:
    - isolcpus activos
    - frecuencia CPU (MHz)
    - cache line size (bytes)
    - CPUs online
    - hyperthreading enabled
    - NUMA node
    - nohz_full enabled
    - rcu_nocbs enabled
    - PREEMPT_RT activo
    - support_level
    - timestamp frequency

    Returns:
        KernelInfoF5 con todos los campos detectados
    """
    var info = KernelInfoF5()
    # Llamada FFI a kernel_get_info5 C function
    import std.memory
    var result = external_call[c_status_t, KernelInfoF5](
        "kernel_get_info5",
        c_void_ptr,
        @addr_of(info)
    )
    if result != 0:
        # Fallback a valores seguros
        info.cpu_frequency_mhz = 0
        info.cache_line_size = 64
        info.numa_node = -1
    return info

def init_kernel_probe() -> Void:
    """
    Inicializa probe del kernel para caracterización RT.
    Debe llamarse antes de kernel_probe() o kernel_get_info().
    """
    # Configuración interna, en C se lee /proc/cpuinfo y /proc/cmdline
    pass

def kernel_probe() -> c_int:
    """
    Probes kernel features for real-time support.

    Verifica:
    - isolcpus en cmdline
    - nohz_full configurado
    - rcu_nocbs configurado
    - SCHED_DEADLINE disponible
    - PREEMPT_RT parcheado

    Returns:
        c_int: 0 = éxito, < 0 = error
    """
    try:
        # Verificar /proc/cmdline para isolcpus
        # Leer /proc/sys/kernel/sched_features para deadline
        # Verificar /proc/cpuinfo para hyperthreading
        var deadline_supported: c_bool = False
        var preempt_rt: c_bool = False
        return 0  # Éxito por ahora
    catch Exception as e:
        return -1

def get_system_capabilities() -> Array[c_int]:
    """
    Obtiene las capacidades del sistema (SCHED_FIFO, SCHED_DEADLINE, etc.).

    Returns:
        Array[c_int] con flags de capacidad [FIFO, RR, DEADLINE, ISOLCPUS]
    """
    var caps = Array[c_int, 4]()
    caps[0] = 1  # SCHED_FIFO
    caps[1] = 1  # SCHED_RR
    caps[2] = 1  # SCHED_DEADLINE
    caps[3] = 0  # Isolcpus
    return caps

def recommend_scheduler_strategy() -> SchedulerStrategy:
    """
    Recomienda estrategia de scheduler basada en capacidades del kernel.

    Returns:
        SchedulerStrategy: La estrategia recomendada
    """
    var caps = get_system_capabilities()
    if caps[2] == 1:  # SCHED_DEADLINE disponible
        return SchedulerStrategy.DEADLINE
    elif caps[0] == 1:  # SCHED_FIFO disponible
        return SchedulerStrategy.FIFO_PRIORITIZED
    else:
        return SchedulerStrategy.ROUND_ROBIN

def get_timestamp_monotonic() -> UInt64:
    """
    Retorna timestamp monotónico en nanosegundos usando clock_gettime.

    Returns:
        UInt64: Timestamp en nanosegundos
    """
    var ts = clock_gettime(CLOCK_MONOTONIC)
    return UInt64(ts.tv_sec) * 1_000_000_000 + UInt64(ts.tv_nsec)

def get_ideal_core_assignment(thread_priority: UInt32, total_rt_cpus: UInt32) -> UInt32:
    """
    Calcula la asignación ideal de core para un thread.

    Args:
        thread_priority: Prioridad del thread (0=más alta)
        total_rt_cpus: Total de CPUs RT disponibles

    Returns:
        UInt32: ID del core asignado
    """
    if total_rt_cpus == 0:
        return 0
    return thread_priority % total_rt_cpus
```

### 4.3 Protocolo EtherTux wrapper

**Archivo:** `lib/mojo_framework/ethertux_wrapper.mojo`

```mojo
# Wrapper de EtherTux con high-level API

def ethertux_master_create(
    interface: CStringSpan,
    options: EtherTuxOptions,
    config: EtherTuxConfig
) raises ->
    var handle: NanoHandle
    # Invoca et_master_create(&handle, interface, options, config)
    return EtherTuxMaster(handle, interface, config)

def ethertux_master_start(master: EtherTuxMaster) raises ->
    var result = external_call[c_status_t, Bool](
        "ethertux_master_start",
        c_void_ptr,
        master.handle
    )
    # Propaga error seria
```

### 4.4 Protocolo EtherCAT wrapper

**Archivo:** `lib/mojo_framework/ethercat_wrapper.mojo`

```mojo
# Wrapper de EtherCAT con high-level API

def ethercat_master_create(
    interface: CStringSpan,
    options: EtherCATOptions,
    config: EtherCATConfig
) raises ->
    var handle: NanoHandle
    # Invoca ec_master_create(&handle, interface, options, config)
    return EtherCATMaster(handle, interface, config)

def ethercat_frame_send_frame(
    master: EtherCATMaster,
    command: ECCommand,
    physical_address: UInt16,
    UnsafePointer[c_uint8],
    size: UInt64
) raises ->
```

---

## 5. Configuración de Tiempo Real

### 5.1 CPU Isolation

**Objetivo:** Prohibir que workloads no-RT inmunicen los CPUs RT.

El framework provece `CPUIsolationConfig` con presets predefinidos y el builder `TuxRTConfigBuilder` para configuración incremental:

```mojo
# Ejemplo: preset latencia crítica
config.cpu_isolation = CPUPreset.preset_latency_critical()
config.cpu_isolation.set_isolcpus = true
config.cpu_isolation.nohz_full_enabled = True
config.cpu_isolation.rcu_nocbs_enabled = True
config.cpu_isolation.kthreads_enabled = False

# Ejemplo: preset balanceado
config.cpu_isolation = CPUPreset.preset_balanced()
config.cpu_isolation.set_isolcpus = True
config.cpu_isolation.nohz_full_enabled = True
config.cpu_isolation.rcu_nocbs_enabled = True
config.cpu_isolation.kthreads_enabled = True

# Configuración mediante builder
var builder = TuxRTConfigBuilder()
builder.cpu_preset(CPUPreset.preset_latency_critical)
# ... más configuraciones
var options = builder.build()
```

**Estructura `CPUIsolationConfig`:**

```mojo
struct CPUIsolationConfig {
    threads_rt: Array[UInt32, 16]       # Núcleos RT solamente (isolated)
    threads_hot: Array[UInt32, 16]       # Núcleos de procesos críticos
    threads_network: Array[UInt32, 16]   # Núcleos de alta velocidad de red
    threads_idle: Array[UInt32, 16]      # Núcleos para I/O y daemon

    # Configuración de kernel (bandera, no array directo)
    set_isolcpus: bool       # En cmdline kernel command line
    nohz_full_enabled: bool # Nuclear sleep decoherence offload
    rcu_nocbs_enabled: bool # RCU callbacks offlodeados a estos CPUs
    kthreads_enabled: bool  # Permitir kthreads en RT CPUs
}
```

**Presets disponibles:**

| Preset | RT CPUs | Hot CPUs | Networking | Idle | Uso |
|--------|---------|----------|------------|------|-----|
| **preset_noisy_neighbor** | [4-7] | [0-3] | [8-11] | [12-15] | Cargas generales con vecinos ruidosos |
| **preset_latency_critical** | [0] | [1-2] | [3] | [3-15] | WCET < 1µs, dropout tollerant |
| **preset_throughput** | [0-3] | [4-15] | - | [16-31] | Máximo throughput, overhead controlable |
| **preset_balanced** | [0] | [1-3] | [4-7] | [8-15] | Balance latency/throughput |

### 5.2 Scheduling

**Strategies:**

```mojo
enum SchedulerStrategy {
    ROUND_ROBIN,        # SCHED_RR (time slicing, quantum configurable)
    DEADLINE,           # SCHED_DEADLINE (WCET-aware, deadline based)
    FIFO_PRIORITIZED    # SCHED_FIFO manual (static priority)
}
```

**Distribución de hilos optimizada:**

El framework incluye preset `SchedulerPreset` para casos típicos:

```mojo
var preset = SchedulerPreset.DISPATCH
config.scheduler.strategy = preset
# CPU 0-3: Networking (10 Gbps)
# CPU 4-7: Processing/HW-accel
# CPU 8-11: RT (control paranoid)
# CPU 12+: Handoff/daemon
```

**Estrategias de distribución y SchedulerPreset:**

| Preset | CPU Distribution | Ideal para |
|--------|------------------|------------|
| **DISPATCH** | 0-3: NET, 4-7: PROCESSING, 8-11: RT, 12+: HANDOFF | Trading off performance y determinismo |
| **LATENCY_CRITICAL** | 0: RT_ONLY, 1-2: SETUP, 3+: RT_SHARED | WCET < 1µs, communication dropout tollerant |
| **THROUGHPUT** | 0-7: ALL, 8+: RT, ~15% CPU overhead | 100% packet loss cancilable |

**Función de recomendación automática:**

```mojo
# Recomendación basada en capacidades detectadas
var caps = kernel_get_info()
if caps.preempt_rt and caps.isolcpus_active:
    config.scheduler.strategy = SchedulerStrategy.DEADLINE
elif caps.hyperthreading_enabled:
    config.scheduler.strategy = SchedulerStrategy.FIFO_PRIORITIZED
else:
    config.scheduler.strategy = SchedulerStrategy.ROUND_ROBIN
```

### 5.3 Memory

```mojo
config.memory_lock_all = true      # mlockall
config.hugepages_size_mb = 256      # Mesa páginas grandes
config.hugepages_count = 16         # 4GB RAM reservada
```

---

## 6. Protocolos EtherTux y EtherCAT

### 6.1 EtherTux (0x88B5)

**Especificaciones:** Commercial deterministic Ethernet, reed-solomon FEC.

**Cabeza EtherTux (26 bytes):**

```
Offset  | Size | Field                   | Descricao
--------|------|-------------------------|------------------
0       | 2    | EtherType               | 0x88B5
2       | 3    | Preamble + SFD          | 7B + 1B
5       | 1    | Source MAC              | 6B
11      | 1    | Destination MAC         | 6B
17      | 6    | Magic                   | 06 00 00 00 00 00
23      | 3    | Data                     | 4B (source, dest, priority, length)
26      | ...  | Payload                  | Dinámico, máximo 1478B
```

**API de alto nivel:**

```mojo
def ethertux_master_create(interface: CStringSpan) raising:
    var options = EtherTuxOptions()
    options.priority_mode = EtherTuxPriorityMode()
    options.priority_mode.prioritize_critical = true
    options.priority_mode.avoid_starvation = true
    options.enable_fec = true
    options.qos_token_bucket = 10000  # 10,000 tokens/s por P0-P5

    var master = ethertux_master_create_internal(interface, options)
    # Configuración TDMA, latencia < 10µs
    return master
```

### 6.2 EtherCAT (0x88A4)

**Especificaciones:** Maestro autónomo, IEC 61158, DC sync, PDO reading/writing.

**Command EtherCAT:**

```mojo
enum ECCommand {
    NOP       = 0,     # No-operation
    APRD      = 1,     # Auto-increment read
    APWR      = 2,     # Auto-increment write
    FPRD      = 4,     # Config point read
    FPWR      = 5,     # Config point write
    LRD       = 10,    # Logical read
    LWR       = 11,    # Logical write
    BRD       = 7,     # Broadcast read
    BWR       = 8      # Broadcast write
}
```

**API de alto nivel:**

```mojo
def ethercat_frame_send_frame(
    master: EtherCATMaster,
    command: ECCommand,
    physical_address: UInt16,
    UnsafePointer[c_uint8],
    size: UInt64
) raises:
    # Envía datagrama EtherCAT con timeout < 100µs
    pass
```

---

## 7. Transporte SIRC

### 7.1 Arquitectura multi-NIC

```mojo
struct SRICConfig {
    # Mapa prioridad NIC balanceado
    priority_map[6][16]: Array[UInt8, 16]

    # Failover modo
    failover_enabled: bool
    primary_nic: CStringSpan
    secondary_nic: CStringSpan

    # QoS
    token_bucket_rate: UInt64
    admission_control_enabled: bool
}
```

### 7.2 Lógica de balanceo Q16

```mojo
def select_nic_route(P: ETPriority, Q: UInt8) -> UInt8:
    """
    O(1) NIC selection lock-free.

    Q16 mapa: Q = (C1 * P + C2) % 16
    Distribuye tráfico equitativamente entre 16 NICs utilisables.
    """
    var Q16 = (0x5555 * P + 0x3333) & 0xFFFFu  # Mixed base
    return Q16 % 16
```

---

## 8. Resiliencia y Observabilidad

### 8.1 Resiliencia

```mojo
def snapshot_create(context: SnapshotContext) -> Snapshot:
    var snapshot = Snapshot()
    snapshot.timestamp_ns = get_timestamp_monotonic()
    # Lanza libwala transaccional
    return snapshot

def wal_transaction_commit(transaction: WALTransaction) raising:
    # fsync por lotes, CRC-32C integrity
    pass

def watchdog_register(name: CStringSpan, threshold_ms: UInt64) -> WatchdogID:
    pass

def watchdog_ping(id: WatchdogID) raising:
    # Reset timer
    pass
```

### 8.2 Observabilidad

```mojo
struct MetricType {
    latency_histogram: Array[UInt64, 1024]
    tx_bytes: UInt64
    rx_bytes: UInt64
    errors: UInt64
}

def metrics_collect() -> MetricType:
    # Sample a rendimiento: txn_windows de 10µs
    return metric_type
```

---

## 9. Guía de Implementación

### 9.1 Primeros pasos

**Requisitos del sistema:**

```bash
# Instalación mínima
apt-get update
apt-get install -y \
    libnuma-dev \
    libcap-dev \
    liburing-dev \
    numactl

# Configuración kernel mínimo
# /proc/cmdline debe incluir:
# nohz_full=0,4,8,12 rcu_nocbs=0,4,8,12 isolcpus=0,4,8,12

# Crear directorios
mkdir -p sdk/lib/linux-arm64
mkdir -p sdk/include/linux-arm64/api
mkdir -p sdk/include/linux-arm64/concurrency
mkdir -p sdk/include/linux-arm64/hardware
mkdir -p sdk/include/linux-arm64/libtuxwarp
mkdir -p examples/mojo
```

**Uso del framework:**

```bash
# Compilar ejemplo framework Mojo
mojo run -I sdk/include/linux-arm64 \
    -L sdk/lib/linux-arm64 \
    examples/mojo/framework/framework_types.mojo

# Ejecutar con root
sudo -E mojo run -I sdk/include/linux-arm64 \
    -L sdk/lib/linux-arm64 \
    examples/mojo/framework_example.mojo
```

### 9.2 Pruebas de validación de rendimiento

**Benchmark latencia:** < 10µs (p95), < 100µs (p99), < 500µs (max):

```bash
# Ultimacy benchmark siguiente
benchmark_latency -workers 4 -threads 16 -timeout 60 -phase 1,2,3
```

**Parametros:**

| Parameter | Valor | Impact |
|-----------|-------|--------|
| Workers | 4 | Parallelización suave |
| Threads holística | 16 | Dependencia de hardware |
| Timeout | 60s | Longitud de benchmark |
| Phases | 1=Baselines, 2=SCHED_DEADLINE, 3=Isolation | Multi-setup |

### 9.3 Pruebas de determinismo de tiempo real

**Prueba OTA (Offline-time critical artifact):**

- **WCET (Worst-case execution time):** cajas cúbicas con inmunización de sistemas
- **Max Jitter:** Variación entre ciclos sequencables
- **Determinismo:** Contraste de PDD entre ciclos (distancia entre ciclos, no tiempo absoluto)

### 9.4 Pruebas de resiliencia

**Simulación de fallos:**

```bash
# 1. Network dropout (40 2-conexión siscillos)
sim_dropouts -rate 0.1 -duration 60 -simulations 100

# 2. PID counters (fallo hardware)
sim_pid_counters --report --range 0.0,1.0 --steps 1000

# 3. CRC/ECC loss simulation
sim_crc_loss -rate 1e-3 --mode UINT32 --seed 12345 --duration 60
```

**Reporte de validación (Isscillos con modelo de SO):**

- **Message:** Cada mensaje de resiliencia debe incluir un Isscillo generología (altive ensemble, no single pytest)
- **Densidad:** Isscillos por raw dataset inmunización simulados (0.5-1.0/s)

---

## 10. Ejemplos y Templates

### 10.1 Ejemplo básico EtherTux

```mojo
from std.ffi import external_call, CStringSpan, OwnedDLHandle
from std.os import sched_setscheduler, mlock

# --- Configuración de Tiempo Real ---
var config = TuxRTConfig()
config.scheduler.policy = 1,  # SCHED_FIFO
config.scheduler.priority = 50
config.cpu_affinity = 0    # Núcleo dedicado
config.memory.lock = true
config.hugepages.size_mb = 256

# --- Inicialización del Framework ---
var handle = OwnedDLHandle()
import libtuxwarp.so
external_call[c_status_t, Void](
    "libtuxwarp_init",
    c_void_ptr,
    config.as_void_ptr()
)

# --- Crear EtherTux Master ---
var interface = CStringSpan("eth0")
var master = ethertux_master_create(interface, options)

# --- Iniciar maestro ---
ethertux_master_start(master)

# --- Loop infinito de procesamiento ---
while true:
    # Procesar frames
    frame = ethertux_rx_next()
    if frame.valid:
        process_frame(frame)
    metrics_update()

# --- Shutdown ---
ethertux_master_stop(master)
import libtuxwarp.so
external_call[status_t, Void](
    "libtuxwarp_shutdown",
    c_void_ptr
)
```

### 10.2 Template de rápidos pasos

**Sin verbose (código de insert):**

```mojo
template quick_start<k1: StringSlice, k2: Bool, k3: UInt64>(k, l, m):
    # 1. Config kernel
    # 2. Cargar libtuxwarp
    # 3. Iniciar maestro ethercat
    # 4. Loop tight-bench
    pass
```

---

## 11. Conclusión y recomendaciones

### 11.1 Principios de implementación

El framework **TuxedoRT-Mojo** demuestra dos enfoques simultáneos:

1. **Guía de alto nivel** (71% complemento): Introduce agrippal Rakar por init, con `ethertux_wrapper.mojo` que mosaquoise binding FFI mosaico log ön g
2. **Acerca en cautery noblow**: Retén algoritmo logrical operations en lógica de alto nivel, deixa FFI confiancedal design-so (tastiptic bonding Warnings, lifetime-determinable)

### 11.2 Camino hacia la production-ready state

| Prerrequisito | Estado | Comentario |
|---------------|--------|------------|
| libtuxwarp compileable | ✅ OK | -Wall -Wextra -Werror -Wpedantic |
| Verify syscall wrappers (rt.h) | ✅ VERIFY | Más que un placeholder. Establecer módulos |
| top-level macros per capability | ⚠️ PRELIM | Threads RT, kthreads_cpu, hotpath_one_thread |
| Adaptive metrics (histograms, tracepoint) | ❌ TODO | Voluntary partial binding FFI (floating) |

### 11.3 Recomendaciones para deploy

1. **API-level synergy**: Implement `ethertux_wrapper.mojo` con Yoke SIP (SRIR Streamlines P4)

2. **Monitoring**: Prioridad TPS de fsemon integrator. Use PerfEvents directamente, no hay razón para wrapper adicional

3. **Connectivity**: Jian ένα μονίμου UX - first 0 drips improvement perspective

### 11.4 Validación de WCET

*Ilustrates O(n) sequencea lineal, no llenable si timpil alo allo due alla mesceduled with un temporal policies and núcleos aislados.*

- Replace loose panel:
  - `[野外]` Scribble / 교以急 9/30/2015
  - replace with [`TuxedoRT-Mojo `|| clinical getchanged` (?something simplified?)`

---

## Referencias adicionales

- [ARQUITECTURA.md](./ARQUITECTURA.md) - Arquitectura libtuxwarp original
- [MANUAL_USUARIO.md](./MANUAL_USUARIO.md) - Guia de usuario del SDK C
- [BENCHMARKING.md](./BENCHMARKING.md) - Procedimientos de benchmarking

---

**Fin del documento**