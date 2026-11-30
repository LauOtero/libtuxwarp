# =============================================================================
# Tipos y Configuraciones del Framework TuxedoRT-Mojo
#
# Este archivo define todos los tipos públicos del framework que un desarrollador
# usaría al interactuar con las APIs de alto nivel de EtherTux y EtherCAT.
# Sintaxis verificada contra Mojo 1.2.0: sin `enum` nativo (se usa `EnumLike`),
# sin `type` (se usa `comptime`), sin `UnsafePointer` (se usa `MutPointer`).
# PascalCase para structs expuestos, snake_case para funciones.
# =============================================================================

from std.ffi import external_call
from std.memory import MutPointer
from std.origin import MutAnyOrigin, MutOrigin
from std.math import clamp

# =============================================================================
# Estado del Framework
# =============================================================================

# Handle universal para cualquier subsistema (opaco; 0 == inválido)
comptime NanoHandle = UInt64

# =============================================================================
# Status Types
# =============================================================================

# Status code retornado por todas las funciones del framework.
# Es un enum ABIERTO (existen valores del SO fuera de las constantes nombradas),
# por eso `_enum_is_exhaustive = False` y todo `match` debe incluir `case _`.
@fieldwise_init
struct FrameworkStatus(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime SUCCESS = Self(0)
    comptime ERROR_INIT = Self(-1)
    comptime ERROR_MEMORY = Self(-2)
    comptime ERROR_CPU = Self(-3)
    comptime ERROR_TIMEOUT = Self(-4)
    comptime ERROR_INVALID = Self(-5)
    comptime ERROR_NO_HARDWARE = Self(-6)
    comptime ERROR_NOTSUP = Self(-7)
    comptime ERROR_STATE = Self(-8)
    comptime ERROR_IO = Self(-9)
    comptime ERROR_CORRUPT = Self(-10)
    comptime ERROR_FULL = Self(-11)
    comptime ERROR_BACKPRESSURE = Self(-12)
    comptime ERROR_DROPPED = Self(-13)
    comptime ERROR_NOTFOUND = Self(-14)

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "SUCCESS".value,
        "ERROR_INIT".value,
        "ERROR_MEMORY".value,
        "ERROR_CPU".value,
        "ERROR_TIMEOUT".value,
        "ERROR_INVALID".value,
        "ERROR_NO_HARDWARE".value,
        "ERROR_NOTSUP".value,
        "ERROR_STATE".value,
        "ERROR_IO".value,
        "ERROR_CORRUPT".value,
        "ERROR_FULL".value,
        "ERROR_BACKPRESSURE".value,
        "ERROR_DROPPED".value,
        "ERROR_NOTFOUND".value,
    ].values
    comptime _enum_case_types = TypeList.splat[15, NoneType].values

    # Mapea el valor de respaldo a su índice de caso (0 -> SUCCESS, -n -> n-ésimo).
    def _get_enum_discriminant(self) -> Int:
        if self.value == 0:
            return 0
        return Int(-self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "FrameworkStatus no tiene payload"

    # Devuelve True si el status representa éxito.
    def is_success(self) -> Bool:
        return self.value == 0

    # Devuelve True si el status representa un error.
    def is_error(self) -> Bool:
        return self.value != 0

    # Cadena legible del status (para logging estructurado).
    def name(self) -> String:
        match self:
            case .SUCCESS:
                return "SUCCESS"
            case .ERROR_INIT:
                return "ERROR_INIT"
            case .ERROR_MEMORY:
                return "ERROR_MEMORY"
            case .ERROR_CPU:
                return "ERROR_CPU"
            case .ERROR_TIMEOUT:
                return "ERROR_TIMEOUT"
            case .ERROR_INVALID:
                return "ERROR_INVALID"
            case .ERROR_NO_HARDWARE:
                return "ERROR_NO_HARDWARE"
            case .ERROR_NOTSUP:
                return "ERROR_NOTSUP"
            case .ERROR_STATE:
                return "ERROR_STATE"
            case .ERROR_IO:
                return "ERROR_IO"
            case .ERROR_CORRUPT:
                return "ERROR_CORRUPT"
            case .ERROR_FULL:
                return "ERROR_FULL"
            case .ERROR_BACKPRESSURE:
                return "ERROR_BACKPRESSURE"
            case .ERROR_DROPPED:
                return "ERROR_DROPPED"
            case .ERROR_NOTFOUND:
                return "ERROR_NOTFOUND"
            case _:
                return "ERROR_UNKNOWN"

# =============================================================================
# Configuración EtherTux
# =============================================================================

# Estrategia de prioridad EtherTux.
@fieldwise_init
struct EtherTuxPriorityMode(EnumLike, TrivialRegisterPassable):
    var value: Int32

    # Priorizar tramas críticas en rutas express
    comptime CRITICAL_EXPRESS = Self(0)
    # Mapeo dinámico de prioridad (LAPM) bajo carga
    comptime LAPM_DYNAMIC = Self(1)
    # Antibloqueo: P0 preempt bajo tráfico P3-P5
    comptime ANTI_BLOCKING = Self(2)
    # Híbrido: expreso con sobrepeso de backlog
    comptime HYBRID = Self(3)

    comptime _enum_case_names = ParameterList.of[
        "CRITICAL_EXPRESS".value,
        "LAPM_DYNAMIC".value,
        "ANTI_BLOCKING".value,
        "HYBRID".value,
    ].values
    comptime _enum_case_types = TypeList.splat[4, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EtherTuxPriorityMode no tiene payload"

# Opciones de alto nivel para EtherTux.
# `callback_addr` es la dirección de una función de notificación de métricas
# (0 == sin callback); se modela como entero para evitar punteros anulables.
struct EtherTuxOptions(Copyable, Movable):
    var priority_mode: EtherTuxPriorityMode
    var enable_fec: Bool
    var qos_token_bucket: UInt64
    var statistics_interval_sec: UInt64
    var callback_addr: UInt64

    def __init__(
        out self,
        priority_mode: EtherTuxPriorityMode = EtherTuxPriorityMode.CRITICAL_EXPRESS,
        enable_fec: Bool = True,
        qos_token_bucket: UInt64 = 1000,
        statistics_interval_sec: UInt64 = 1,
        callback_addr: UInt64 = 0,
    ):
        self.priority_mode = priority_mode
        self.enable_fec = enable_fec
        self.qos_token_bucket = qos_token_bucket
        self.statistics_interval_sec = statistics_interval_sec
        self.callback_addr = callback_addr

@fieldwise_init
struct EtherTuxConfig(Copyable, Movable):
    # Socket options O_NONBLOCK | O_CLOEXEC
    var socket_flags: UInt32
    # Tamaño de buffer MTU (bytes)
    var mtu_size: UInt32
    # Timeout mínimo para recepción de frames (microsegundos)
    var recv_timeout_us: UInt32
    # Configuración de prioridades
    var priority_mode: EtherTuxPriorityMode

struct EtherTuxMetrics(Copyable, Movable):
    # Métricas en tiempo real
    var tx_frames: UInt64
    var rx_frames: UInt64
    var tx_bytes: UInt64
    var rx_bytes: UInt64
    var dups: UInt64
    var errors: UInt64
    var q_push_back: UInt64
    var q_dropped: UInt64
    # Topología
    var node_count: UInt32
    var used_nodes: UInt32
    var flows: UInt32

    def __init__(out self):
        self.tx_frames = 0
        self.rx_frames = 0
        self.tx_bytes = 0
        self.rx_bytes = 0
        self.dups = 0
        self.errors = 0
        self.q_push_back = 0
        self.q_dropped = 0
        self.node_count = 0
        self.used_nodes = 0
        self.flows = 0

# =============================================================================
# Configuración EtherCAT
# =============================================================================

@fieldwise_init
struct EtherCATConfigMode(EnumLike, TrivialRegisterPassable):
    var value: Int32

    # Auto-detección de modo master
    comptime MASTER_AUTO = Self(0)
    # Reinicio en frío de esclavas
    comptime MASTER_COLD_START = Self(1)
    # Reinicio en caliente desde snapshot previo
    comptime WARM_START = Self(2)

    comptime _enum_case_names = ParameterList.of[
        "MASTER_AUTO".value, "MASTER_COLD_START".value, "WARM_START".value
    ].values
    comptime _enum_case_types = TypeList.splat[3, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EtherCATConfigMode no tiene payload"

@fieldwise_init
struct EtherCATWatchdogMode(EnumLike, TrivialRegisterPassable):
    var value: Int32

    # Sin watchdog activo
    comptime OFFLINE = Self(0)
    # Watchdog estricto
    comptime ONLINE = Self(1)
    # Watchdog suave con auto-recuperación
    comptime SOFT = Self(2)

    comptime _enum_case_names = ParameterList.of[
        "OFFLINE".value, "ONLINE".value, "SOFT".value
    ].values
    comptime _enum_case_types = TypeList.splat[3, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EtherCATWatchdogMode no tiene payload"

# Opciones de alto nivel para EtherCAT.
# `event_callback_addr` es la dirección de una función de eventos (0 == sin callback).
struct EtherCATOptions(Copyable, Movable):
    var mode: EtherCATConfigMode
    var watchdog: EtherCATWatchdogMode
    var slave_timeout_us: UInt32
    var poll_interval_ms: UInt32
    var enable_checksums: Bool
    var event_callback_addr: UInt64

    def __init__(
        out self,
        mode: EtherCATConfigMode = EtherCATConfigMode.MASTER_AUTO,
        watchdog: EtherCATWatchdogMode = EtherCATWatchdogMode.ONLINE,
        slave_timeout_us: UInt32 = 1000,
        poll_interval_ms: UInt32 = 10,
        enable_checksums: Bool = True,
        event_callback_addr: UInt64 = 0,
    ):
        self.mode = mode
        self.watchdog = watchdog
        self.slave_timeout_us = slave_timeout_us
        self.poll_interval_ms = poll_interval_ms
        self.enable_checksums = enable_checksums
        self.event_callback_addr = event_callback_addr

@fieldwise_init
struct EtherCATConfig(Copyable, Movable):
    # Número de esclavas configuradas
    var num_slaves: UInt8
    # Timeout de ciclo (microsegundos)
    var cycle_timeout_us: UInt32
    # Frecuencia DC sync (Hz)
    var dc_sync_frequency: UInt32
    # Modo de configuración
    var config_mode: EtherCATConfigMode
    # Estrategia de watchdog
    var watchdog_mode: EtherCATWatchdogMode

struct EtherCATMetrics(Copyable, Movable):
    # Métricas por esclava
    var slaves_running: UInt64
    var slaves_error: UInt64
    var slaves_hung: UInt64
    var tx_dgrams: UInt64
    var rx_dgrams: UInt64
    # Período de ciclo medido
    var cycle_time_us: UInt64
    var cycle_deviation_us: UInt64
    # Topología
    var num_slaves_configured: UInt8

    def __init__(out self):
        self.slaves_running = 0
        self.slaves_error = 0
        self.slaves_hung = 0
        self.tx_dgrams = 0
        self.rx_dgrams = 0
        self.cycle_time_us = 0
        self.cycle_deviation_us = 0
        self.num_slaves_configured = 0

# =============================================================================
# Configuración CPU Isolation
# =============================================================================

@fieldwise_init
struct SchedulerStrategy(EnumLike, TrivialRegisterPassable):
    var value: Int32

    # SCHED_RR (time slicing)
    comptime ROUND_ROBIN = Self(0)
    # SCHED_DEADLINE (consciente del WCET)
    comptime DEADLINE = Self(1)
    # SCHED_FIFO manual
    comptime FIFO_PRIORITIZED = Self(2)

    comptime _enum_case_names = ParameterList.of[
        "ROUND_ROBIN".value, "DEADLINE".value, "FIFO_PRIORITIZED".value
    ].values
    comptime _enum_case_types = TypeList.splat[3, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "SchedulerStrategy no tiene payload"

# Centinela de "CPU no fijada" para los grupos de aislamiento. Se usa un valor
# fuera de rango (0xFFFFFFFF) en lugar de 0 porque la CPU 0 es una CPU válida:
# así se puede contar la longitud del prefijo fijado sin ambigüedad.
comptime CPU_UNSET = UInt32(0xFFFFFFFF)

# Mapa de aislamiento de CPU: cuatro grupos de hasta 16 CPUs cada uno.
struct CPUIsolationConfig(Copyable, Movable):
    # CPUs RT exclusivas (entradas `CPU_UNSET` == sin fijar)
    var threads_rt: Array[UInt32, 16]
    # CPUs para hot paths (cálculo crítico)
    var threads_hot: Array[UInt32, 16]
    # CPUs para red de alta velocidad
    var threads_network: Array[UInt32, 16]
    # CPUs para I/O y daemon
    var threads_idle: Array[UInt32, 16]
    # Flags de configuración del kernel
    var set_isolcpus: Bool
    var nohz_full_enabled: Bool
    var rcu_nocbs_enabled: Bool
    var kthreads_enabled: Bool

    def __init__(out self):
        self.threads_rt = Array[UInt32, 16](fill=CPU_UNSET)
        self.threads_hot = Array[UInt32, 16](fill=CPU_UNSET)
        self.threads_network = Array[UInt32, 16](fill=CPU_UNSET)
        self.threads_idle = Array[UInt32, 16](fill=CPU_UNSET)
        self.set_isolcpus = False
        self.nohz_full_enabled = False
        self.rcu_nocbs_enabled = False
        self.kthreads_enabled = False

    # Número de CPUs RT fijadas (prefijo contiguo distinto del centinela).
    # El ABI C lee `enabled_cpus[i]` solo para `i < num_cpus`, por lo que basta
    # con contar el prefijo hasta la primera entrada `CPU_UNSET`.
    def rt_cpu_count(self) -> Int:
        var count = 0
        for i in range(16):
            if self.threads_rt[i] == CPU_UNSET:
                break
            count += 1
        return count

# =============================================================================
# TuxRTConfigBuilder - Builder Pattern para configuración TuxRT
# =============================================================================
#
# Uso: TuxRTConfigBuilder().scheduler_strategy(...).mode_latency(True).build()
#
# El builder valida invariantes en build() time y encadena métodos devolviendo
# `Self` por movimiento (patrón fluido).

struct TuxRTConfigBuilder(Movable):
    var _cpu_isolation: CPUIsolationConfig
    var _scheduler_strategy: SchedulerStrategy
    var _kthreads_enabled: Bool
    var _memory_lock_all: Bool
    var _mode_latency: Bool
    var _hugepages_size_mb: UInt64
    var _hugepages_count: UInt64
    var _protocol_ethertux: EtherTuxOptions
    var _protocol_ethercat: EtherCATOptions
    var _benchmark_freq_hz: UInt64

    # Constructor por defecto con valores sensatos (preset balanceado).
    def __init__(out self):
        self._cpu_isolation = preset_cpu_balanced()
        self._scheduler_strategy = SchedulerStrategy.ROUND_ROBIN
        self._kthreads_enabled = True
        self._memory_lock_all = False
        self._mode_latency = False
        self._hugepages_size_mb = 0
        self._hugepages_count = 0
        self._protocol_ethertux = EtherTuxOptions()
        self._protocol_ethercat = EtherCATOptions()
        self._benchmark_freq_hz = 1000

    # --- Configuración de CPU ---
    def cpu_isolation(var self, var config: CPUIsolationConfig) -> Self:
        self._cpu_isolation = config^
        return self^

    # --- Configuración de scheduler ---
    def scheduler_strategy(var self, strategy: SchedulerStrategy) -> Self:
        self._scheduler_strategy = strategy
        return self^

    # --- Configuración de memoria ---
    def memory_lock_all(var self, lock: Bool) -> Self:
        self._memory_lock_all = lock
        return self^

    def hugepages_size_mb(var self, size: UInt64) -> Self:
        self._hugepages_size_mb = size
        return self^

    def hugepages_count(var self, count: UInt64) -> Self:
        self._hugepages_count = count
        return self^

    # --- Configuración de protocolos ---
    def ethertux_options(var self, var options: EtherTuxOptions) -> Self:
        self._protocol_ethertux = options^
        return self^

    def ethercat_options(var self, var options: EtherCATOptions) -> Self:
        self._protocol_ethercat = options^
        return self^

    # --- Configuración RT ---
    def mode_latency(var self, mode: Bool) -> Self:
        self._mode_latency = mode
        return self^

    def benchmark_freq_hz(var self, freq: UInt64) -> Self:
        self._benchmark_freq_hz = freq
        return self^

    # Construye FrameworkOptions validando los invariantes.
    # Lanza Error si hugepages_count > 0 pero no se fijó el tamaño de página.
    def build(self) raises -> FrameworkOptions:
        if self._hugepages_count > 0 and self._hugepages_size_mb == 0:
            raise Error(
                "hugepages_size_mb debe ser > 0 si hugepages_count > 0"
            )
        return FrameworkOptions(
            cpu_isolation=self._cpu_isolation.copy(),
            scheduler_strategy=self._scheduler_strategy,
            kthreads_enabled=self._kthreads_enabled,
            memory_lock_all=self._memory_lock_all,
            hugepages_size_mb=self._hugepages_size_mb,
            hugepages_count=self._hugepages_count,
            protocol_ethertux=self._protocol_ethertux.copy(),
            protocol_ethercat=self._protocol_ethercat.copy(),
            mode_latency=self._mode_latency,
            benchmark_freq_hz=self._benchmark_freq_hz,
        )

# =============================================================================
# Configuración Framework
# =============================================================================

@fieldwise_init
struct FrameworkOptions(Copyable, Movable):
    # CPU & Threading
    var cpu_isolation: CPUIsolationConfig
    var scheduler_strategy: SchedulerStrategy
    var kthreads_enabled: Bool
    # Memoria & Locking
    var memory_lock_all: Bool
    var hugepages_size_mb: UInt64
    var hugepages_count: UInt64
    # Protocolos
    var protocol_ethertux: EtherTuxOptions
    var protocol_ethercat: EtherCATOptions
    # Opciones RT
    var mode_latency: Bool
    var benchmark_freq_hz: UInt64

# =============================================================================
# Eventos del Framework
# =============================================================================

# Evento espejo de `event_t` del ABI C:
#   struct CACHE_ALIGNED { uint64 sequence; uint64 timestamp_ns;
#                          uint32 cpu_id; uint8 data[56]; };
# CRÍTICO: `CACHE_ALIGNED` alinea a 64 bytes, por lo que `sizeof(event_t)` es
# 128 bytes (76 bytes de payload redondeados al múltiplo de 64). El kernel de
# libtuxwarp copia el evento con `memcpy(out, slot, sizeof(event_t))`; si el
# espejo Mojo fuese menor, el memcpy desbordaría el buffer. El relleno `_pad`
# garantiza los 128 bytes exactos.
comptime EVENT_DATA_BYTES = 56
comptime EVENT_PAD_BYTES = 52
comptime EVENT_SIZE_BYTES = 128

struct FrameworkEvent(Copyable, Movable):
    # Secuencia monótona global
    var sequence: UInt64
    # Timestamp CLOCK_MONOTONIC en nanosegundos
    var timestamp_ns: UInt64
    # CPU de origen
    var cpu_id: UInt32
    # Payload del evento (máx. 56 bytes)
    var data: Array[UInt8, EVENT_DATA_BYTES]
    # Relleno hasta `sizeof(event_t)` == 128 bytes (alineación de línea de caché)
    var _pad: Array[UInt8, EVENT_PAD_BYTES]

    def __init__(out self):
        self.sequence = 0
        self.timestamp_ns = 0
        self.cpu_id = 0
        self.data = Array[UInt8, EVENT_DATA_BYTES](fill=UInt8(0))
        self._pad = Array[UInt8, EVENT_PAD_BYTES](fill=UInt8(0))

# =============================================================================
# Snapshot de Resiliencia
# =============================================================================

# Vista de alto nivel sobre un snapshot de resiliencia.
# Genérica sobre el origen del buffer (los campos no pueden exponer AnyOrigin).
@fieldwise_init
struct FrameworkSnapshot[origin: MutOrigin](Copyable, Movable):
    # Identificador único
    var id: UInt64
    # Timestamp CLOCK_MONOTONIC
    var timestamp_ns: UInt64
    # Puntero al buffer reservado
    var data: MutPointer[UInt8, Self.origin]
    # Tamaño del snapshot en bytes
    var size: UInt64

# =============================================================================
# Token Bucket QoS
# =============================================================================

# Token bucket determinista para control de caudal por prioridad.
struct TokenBucket(Copyable, Movable):
    # Tasa en tokens/segundo
    var rate: UInt64
    # Ráfaga máxima en tokens
    var burst: UInt64
    # Tokens disponibles actualmente
    var current: UInt64
    # Timestamp de la última actualización (ns)
    var last_update_ns: UInt64

    def __init__(
        out self, rate: UInt64, burst: UInt64, last_update_ns: UInt64 = 0
    ):
        self.rate = rate
        self.burst = burst
        self.current = burst
        self.last_update_ns = last_update_ns

    # Recarga tokens según el tiempo transcurrido y consume uno.
    # Devuelve True si había token disponible.
    def try_consume(mut self, now_ns: UInt64) -> Bool:
        var elapsed_ns = now_ns - self.last_update_ns
        self.last_update_ns = now_ns
        var added = (elapsed_ns * self.rate) // 1_000_000_000
        self.current = clamp(self.current + added, 0, self.burst)
        if self.current > 0:
            self.current -= 1
            return True
        return False

# =============================================================================
# Utilidades
# =============================================================================

# Timestamp monótono en nanosegundos (delega en el ABI C de libtuxwarp).
def get_timestamp_monotonic() -> UInt64:
    return external_call["get_timestamp_ns", UInt64]()

# Tiempo transcurrido en nanosegundos desde `start_ns`.
def get_elapsed_ns(start_ns: UInt64) -> UInt64:
    return get_timestamp_monotonic() - start_ns

# Restringe `val` al rango [min_val, max_val].
def clamped(val: UInt64, min_val: UInt64, max_val: UInt64) -> UInt64:
    return clamp(val, min_val, max_val)

# =============================================================================
# Presets de aislamiento de CPU
# =============================================================================

# Asigna una secuencia de CPUs a un grupo del mapa de aislamiento.
def _fill_group(mut group: Array[UInt32, 16], var start: UInt32, count: Int):
    for i in range(count):
        if i >= 16:
            break
        group[i] = start + UInt32(i)

# Preset balanceado (por defecto del builder).
def preset_cpu_balanced() -> CPUIsolationConfig:
    var config = CPUIsolationConfig()
    _fill_group(config.threads_rt, 0, 2)
    _fill_group(config.threads_hot, 2, 4)
    _fill_group(config.threads_network, 6, 4)
    _fill_group(config.threads_idle, 10, 6)
    config.set_isolcpus = True
    config.nohz_full_enabled = True
    config.rcu_nocbs_enabled = True
    config.kthreads_enabled = True
    return config^

# Preset: vecinos ruidosos (I/O sin aislamiento estricto).
def preset_cpu_noisy_neighbor() -> CPUIsolationConfig:
    var config = CPUIsolationConfig()
    # CPU 0-3: Red
    _fill_group(config.threads_network, 0, 4)
    # CPU 4-11: Procesamiento
    _fill_group(config.threads_hot, 4, 8)
    # CPU 12-15: RT
    _fill_group(config.threads_rt, 12, 4)
    # CPU 16-31: Idle (limitado a 16 entradas)
    _fill_group(config.threads_idle, 16, 16)
    config.set_isolcpus = True
    config.nohz_full_enabled = True
    config.rcu_nocbs_enabled = True
    config.kthreads_enabled = True
    return config^

# Preset: latencia crítica (WCET mínimo).
def preset_cpu_latency_critical() -> CPUIsolationConfig:
    var config = CPUIsolationConfig()
    # Solo CPU 0: RT exclusiva
    config.threads_rt[0] = 0
    # CPU 1-2: hot path
    config.threads_hot[0] = 1
    config.threads_hot[1] = 2
    # CPU 3-15: daemon/propósito general
    _fill_group(config.threads_idle, 3, 13)
    config.set_isolcpus = True
    config.nohz_full_enabled = True
    config.rcu_nocbs_enabled = True
    config.kthreads_enabled = False
    return config^

# Preset: throughput máximo.
def preset_cpu_throughput() -> CPUIsolationConfig:
    var config = CPUIsolationConfig()
    # CPU 0-15: todos procesamiento
    _fill_group(config.threads_hot, 0, 16)
    config.set_isolcpus = False
    config.nohz_full_enabled = False
    config.rcu_nocbs_enabled = False
    config.kthreads_enabled = False
    return config^
