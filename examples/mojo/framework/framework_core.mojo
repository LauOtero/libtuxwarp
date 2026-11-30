# =============================================================================
# Capa FFI del Núcleo TuxedoRT-Mojo — ABI C estable de `libtuxwarp.so`
#
# Enlaza DIRECTAMENTE con los símbolos exportados por la biblioteca:
#   init, tuxwarp_shutdown, event_publish, event_subscribe,
#   benchmark_run, benchmark_run_ex, metrics_report,
#   get_cycles, get_timestamp_ns, detect_platform, abi_version, abi_version_string
#
# Diseño determinista:
#   * Sin asignación dinámica: los espejos de structs C se reservan en la PILA
#     con `stack_allocation` (setup, nunca en la ruta caliente).
#   * Los espejos respetan el layout ABI exacto (ver `comptime assert`).
#   * El handle C (`void*`) se guarda como `UInt64` opaco y se reconstruye como
#     puntero solo en la frontera FFI (los campos de struct no pueden exponer
#     orígenes tipo `MutAnyOrigin`).
#
# Sintaxis verificada contra Mojo 1.2.0 (def / var / comptime / MutPointer /
# stack_allocation / EnumLike).
# =============================================================================

from std.ffi import CStringSpan, c_char, external_call
from std.memory import MutPointer, Pointer, stack_allocation
from std.origin import ImmutAnyOrigin, MutAnyOrigin, MutOrigin
from std.sys import size_of

from framework_types import (
    FrameworkEvent,
    FrameworkOptions,
    FrameworkStatus,
    SchedulerStrategy,
)

# =============================================================================
# Constantes ABI (espejo de libtuxwarp.h)
# =============================================================================

# Número máximo de CPUs que acepta `config_t`.
comptime MAX_CPUS = 16
# Capacidad máxima del ring de eventos del ABI.
comptime MAX_EVENTS = 1048576
# Objetivo de latencia del proyecto (por encima cuenta como pico).
comptime LATENCY_TARGET_NS = UInt64(10000)
# Línea de caché del ABI (`CACHE_LINE`).
comptime CACHE_LINE_BYTES = 64

# Tamaños ABI verificados en tiempo de compilación.
comptime CONFIG_SIZE_BYTES = 136
comptime EVENT_SIZE_BYTES = 128
comptime METRICS_SIZE_BYTES = 128

# =============================================================================
# Enumeraciones del ABI (benchmark_mode_t / platform_t)
# =============================================================================

# Modo de benchmark (`benchmark_mode_t`). Enum ABIERTO: `match` requiere `case _`.
@fieldwise_init
struct BenchmarkMode(EnumLike, TrivialRegisterPassable):
    var value: Int32

    # Latencia de ida y vuelta del anillo de eventos.
    comptime MODE_LATENCY = Self(0)
    # Throughput agregado multi-hilo.
    comptime MODE_THROUGHPUT = Self(1)
    # Jitter (desviación de la distribución).
    comptime MODE_JITTER = Self(2)
    # Estrés sostenido.
    comptime MODE_STRESS = Self(3)
    # Peor caso formal (cola del histograma).
    comptime MODE_WCET = Self(4)
    # Afinidad de IRQ, detección de SMI y refresco de DRAM.
    comptime MODE_IRQ_SMI = Self(5)
    # Ruta TX zero-copy AF_XDP.
    comptime MODE_AF_XDP = Self(6)
    # Ring/cola de eventos con spin-wait (TDMA).
    comptime MODE_EVENTCOUNT = Self(7)

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "MODE_LATENCY".value,
        "MODE_THROUGHPUT".value,
        "MODE_JITTER".value,
        "MODE_STRESS".value,
        "MODE_WCET".value,
        "MODE_IRQ_SMI".value,
        "MODE_AF_XDP".value,
        "MODE_EVENTCOUNT".value,
    ].values
    comptime _enum_case_types = TypeList.splat[8, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "BenchmarkMode no tiene payload"

    # Nombre legible del modo (para logs estructurados).
    def name(self) -> String:
        match self:
            case .MODE_LATENCY:
                return "MODE_LATENCY"
            case .MODE_THROUGHPUT:
                return "MODE_THROUGHPUT"
            case .MODE_JITTER:
                return "MODE_JITTER"
            case .MODE_STRESS:
                return "MODE_STRESS"
            case .MODE_WCET:
                return "MODE_WCET"
            case .MODE_IRQ_SMI:
                return "MODE_IRQ_SMI"
            case .MODE_AF_XDP:
                return "MODE_AF_XDP"
            case .MODE_EVENTCOUNT:
                return "MODE_EVENTCOUNT"
            case _:
                return "MODE_UNKNOWN"

# Plataforma detectada (`platform_t`). Enum ABIERTO.
@fieldwise_init
struct Platform(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime PLATFORM_RPI4 = Self(0)
    comptime PLATFORM_RPI5 = Self(1)
    comptime PLATFORM_JETSON_NANO = Self(2)
    comptime PLATFORM_JETSON_ORIN = Self(3)
    comptime PLATFORM_INTEL_NUC = Self(4)
    comptime PLATFORM_ORANGE_PI5 = Self(5)
    comptime PLATFORM_ROCK5B = Self(6)
    comptime PLATFORM_X86_64_RT = Self(7)
    comptime PLATFORM_GENERIC = Self(8)

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "PLATFORM_RPI4".value,
        "PLATFORM_RPI5".value,
        "PLATFORM_JETSON_NANO".value,
        "PLATFORM_JETSON_ORIN".value,
        "PLATFORM_INTEL_NUC".value,
        "PLATFORM_ORANGE_PI5".value,
        "PLATFORM_ROCK5B".value,
        "PLATFORM_X86_64_RT".value,
        "PLATFORM_GENERIC".value,
    ].values
    comptime _enum_case_types = TypeList.splat[9, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "Platform no tiene payload"

    # Nombre legible de la plataforma.
    def name(self) -> String:
        match self:
            case .PLATFORM_RPI4:
                return "RPI4"
            case .PLATFORM_RPI5:
                return "RPI5"
            case .PLATFORM_JETSON_NANO:
                return "JETSON_NANO"
            case .PLATFORM_JETSON_ORIN:
                return "JETSON_ORIN"
            case .PLATFORM_INTEL_NUC:
                return "INTEL_NUC"
            case .PLATFORM_ORANGE_PI5:
                return "ORANGE_PI5"
            case .PLATFORM_ROCK5B:
                return "ROCK5B"
            case .PLATFORM_X86_64_RT:
                return "X86_64_RT"
            case .PLATFORM_GENERIC:
                return "GENERIC"
            case _:
                return "PLATFORM_UNKNOWN"

# =============================================================================
# Espejos ABI de los structs C
# =============================================================================

# Espejo exacto de `config_t` (136 bytes). El orden y los tipos deben coincidir
# campo a campo con el header C: `init()` hace `memcpy(&core->config, config,
# sizeof(config_t))`, por lo que un layout divergente corrompería el kernel.
# `platform` es un `Platform` (struct de 4 bytes, registro-pasable) que ocupa
# exactamente el mismo hueco que el `platform_t` C.
@fieldwise_init
struct FrameworkConfig(Copyable, Movable):
    # CPUs donde se fijan los hilos de tick (num_cpus == 0 => runtime pull puro)
    var enabled_cpus: Array[UInt32, MAX_CPUS]
    # Número de CPUs válidas en `enabled_cpus`
    var num_cpus: UInt32
    # Tamaño del pool de eventos (0 => DEFAULT_EVENT_POOL_SIZE)
    var event_pool_size: UInt32
    # Tamaño de lote del consumidor
    var batch_size: UInt32
    # Tamaño de pila de los hilos internos (KB)
    var stack_size_kb: UInt32
    # THP/hugepages clásicas
    var use_hugepages: Bool
    # Primer toque NUMA-aware
    var use_numa_aware: Bool
    # Rutas SIMD (memcpy/hash vectorizados)
    var use_simd: Bool
    # Afinidad explícita de hilos
    var use_cpu_affinity: Bool
    # Plataforma declarada (informativa; `detect_platform()` la resuelve)
    var platform: Platform
    # RT-3: mlockall + prefault
    var lock_memory: Bool
    # RT-3: MADV_HUGEPAGE en el pool
    var use_hugepages_2mb: Bool
    # RT-4: exigir isolcpus/nohz_full/rcu_nocbs
    var strict_isolation: Bool
    # RT-1: SCHED_DEADLINE para hilos RT
    var use_deadline: Bool
    # PF-3: cola bounded Vyukov (defecto: MPMC M-S)
    var use_bounded_mpmc: Bool
    # RT-8: worker con timerfd en vez de usleep
    var use_timerfd: Bool
    # RT-1/RT-8: prioridad SCHED_FIFO (0 = auto)
    var rt_priority: UInt32
    # RT-1: presupuesto de ejecución SCHED_DEADLINE
    var deadline_runtime_ns: UInt64
    # RT-1: periodo SCHED_DEADLINE
    var deadline_period_ns: UInt64
    # Período del superframe TDMA (eventcount)
    var cycle_period_ns: UInt64
    # Ventana de guarda antes del evento TDMA
    var spin_guard_ns: UInt64

    def __init__(out self):
        """Configuración neutral en hardware con las rutas SIMD activas."""
        self.enabled_cpus = Array[UInt32, MAX_CPUS](fill=UInt32(0))
        self.num_cpus = 0
        self.event_pool_size = 0
        self.batch_size = 0
        self.stack_size_kb = 0
        self.use_hugepages = False
        self.use_numa_aware = False
        self.use_simd = True
        self.use_cpu_affinity = False
        self.platform = Platform.PLATFORM_GENERIC
        self.lock_memory = False
        self.use_hugepages_2mb = False
        self.strict_isolation = False
        self.use_deadline = False
        self.use_bounded_mpmc = False
        self.use_timerfd = False
        self.rt_priority = 0
        self.deadline_runtime_ns = 0
        self.deadline_period_ns = 0
        self.cycle_period_ns = 0
        self.spin_guard_ns = 0

    def set_cpus(var self, mut cpus: Array[UInt32, MAX_CPUS], count: Int) -> Self:
        """Fija la lista explícita de CPUs para los hilos de tick."""
        self.enabled_cpus = cpus.copy()
        self.num_cpus = UInt32(clamp_int(count, 0, MAX_CPUS))
        return self^

# Espejo exacto de `metrics_t` (128 bytes, 64-byte aligned en C).
@fieldwise_init
struct Metrics(Copyable, Movable):
    var total_events: UInt64
    var total_cycles: UInt64
    var min_latency_ns: UInt64
    var max_latency_ns: UInt64
    var avg_latency_ns: UInt64
    var stddev_ns: UInt64
    var cpu_usage_percent: Float64
    var cache_miss_rate: Float64
    var memory_bandwidth_mbps: UInt64
    var wcet_ns: UInt64
    var best_case_ns: UInt64
    var p50_ns: UInt64
    var p99_ns: UInt64
    var p999_ns: UInt64
    var p9999_ns: UInt64
    var latency_spikes: UInt64

    def __init__(out self):
        self.total_events = 0
        self.total_cycles = 0
        self.min_latency_ns = 0
        self.max_latency_ns = 0
        self.avg_latency_ns = 0
        self.stddev_ns = 0
        self.cpu_usage_percent = 0.0
        self.cache_miss_rate = 0.0
        self.memory_bandwidth_mbps = 0
        self.wcet_ns = 0
        self.best_case_ns = 0
        self.p50_ns = 0
        self.p99_ns = 0
        self.p999_ns = 0
        self.p9999_ns = 0
        self.latency_spikes = 0

# =============================================================================
# Handle opaco del kernel C
# =============================================================================

# Handle del kernel (`handle_t` == `void*`). Se almacena como dirección cruda
# para no exponer orígenes en un campo de struct.
struct TuxWarpHandle(Movable):
    # Dirección del `core_t` opaco (0 == handle inválido)
    var raw: UInt64

    def __init__(out self):
        self.raw = 0

    # True si el handle apunta a un kernel válido.
    def is_valid(self) -> Bool:
        return self.raw != 0

    # Reconstruye el `void*` para la llamada FFI.
    def _opaque(self) -> MutPointer[NoneType, MutAnyOrigin]:
        return MutPointer[NoneType, MutAnyOrigin](
            unsafe_from_address=Int(self.raw)
        )

# =============================================================================
# Compilación de la configuración
# =============================================================================

# Traduce la configuración de alto nivel (`FrameworkOptions`, producida por
# `TuxRTConfigBuilder`) al espejo ABI `config_t` que consume `init()`.
# Devuelve una configuración lista para `tuxwarp_init`.
def framework_config_from_options(
    options: FrameworkOptions,
) -> FrameworkConfig:
    var cfg = FrameworkConfig()
    var isolation = options.cpu_isolation.copy()
    cfg.enabled_cpus = isolation.threads_rt.copy()
    # La CPU 0 es válida: se cuenta el prefijo fijado (no un simple `!= 0`).
    var count = isolation.rt_cpu_count()
    cfg.num_cpus = UInt32(count)
    cfg.use_hugepages = options.hugepages_count > 0
    cfg.use_hugepages_2mb = options.hugepages_size_mb >= 2
    cfg.lock_memory = options.memory_lock_all
    cfg.strict_isolation = (
        isolation.set_isolcpus
        and isolation.nohz_full_enabled
        and isolation.rcu_nocbs_enabled
    )
    cfg.use_cpu_affinity = count > 0
    # `SchedulerStrategy` es un `EnumLike` sin `__eq__`: se compara por valor.
    cfg.use_deadline = (
        options.scheduler_strategy.value == SchedulerStrategy.DEADLINE.value
    )
    cfg.platform = detect_platform()
    return cfg^

# =============================================================================
# Ciclo de vida del kernel
# =============================================================================

# Crea el kernel TuxedoRT con la configuración dada.
# Raises: Error si `init()` devuelve un status distinto de SUCCESS.
def tuxwarp_init(config: FrameworkConfig) raises -> TuxWarpHandle:
    comptime assert size_of[FrameworkConfig]() == CONFIG_SIZE_BYTES, (
        "FrameworkConfig no coincide con sizeof(config_t)"
    )

    # El kernel copia la configuración: reserva en pila y copia el espejo.
    var cfg_slot = stack_allocation[1, FrameworkConfig]()
    cfg_slot[unsafe_offset=0] = config.copy()

    # Ranura de salida `handle_t*` (se interpreta como uint64_t*: mismo tamaño).
    var handle_slot = stack_allocation[1, UInt64]()
    handle_slot[unsafe_offset=0] = UInt64(0)

    var status = FrameworkStatus(
        external_call["init", Int32](handle_slot, cfg_slot)
    )
    if status.is_error():
        raise Error("libtuxwarp init() falló: " + status.name())

    var handle = TuxWarpHandle()
    handle.raw = handle_slot[unsafe_offset=0]
    if not handle.is_valid():
        raise Error("libtuxwarp init() devolvió SUCCESS con handle nulo")
    return handle^

# Arranca el kernel con la configuración por defecto.
def tuxwarp_init_default() raises -> TuxWarpHandle:
    var cfg = FrameworkConfig()
    cfg.platform = detect_platform()
    return tuxwarp_init(cfg)

# Libera todos los recursos del kernel.
def tuxwarp_shutdown(handle: TuxWarpHandle) -> FrameworkStatus:
    if not handle.is_valid():
        return FrameworkStatus.ERROR_INVALID
    return FrameworkStatus(
        external_call["tuxwarp_shutdown", Int32](handle._opaque())
    )

# =============================================================================
# Publicación y consumo de eventos
# =============================================================================

# Publica `size` bytes de `data` en el anillo de eventos del kernel.
# `size` no puede superar los 56 bytes del campo `data` de `event_t`.
def event_publish[
    origin: MutOrigin
](
    handle: TuxWarpHandle, data: MutPointer[UInt8, origin], size: UInt32
) -> FrameworkStatus:
    if not handle.is_valid():
        return FrameworkStatus.ERROR_INVALID
    return FrameworkStatus(
        external_call["event_publish", Int32](handle._opaque(), data, size)
    )

# Espera un evento hasta `timeout_us` microsegundos (0 => no bloqueante).
# Devuelve el status y el evento; en timeout el evento es el neutro.
def event_subscribe(
    handle: TuxWarpHandle, timeout_us: UInt32
) -> Tuple[FrameworkStatus, FrameworkEvent]:
    if not handle.is_valid():
        return (FrameworkStatus.ERROR_INVALID, FrameworkEvent())
    comptime assert size_of[FrameworkEvent]() == EVENT_SIZE_BYTES, (
        "FrameworkEvent no coincide con sizeof(event_t)"
    )

    # El kernel escribe el evento completo con memcpy(event_t): la ranura debe
    # tener 128 bytes y alineación de línea de caché.
    var slot = stack_allocation[1, FrameworkEvent, alignment=CACHE_LINE_BYTES]()
    var status = FrameworkStatus(
        external_call["event_subscribe", Int32](
            handle._opaque(), slot, timeout_us
        )
    )
    if status.is_error():
        return (status, FrameworkEvent())
    return (status, slot[unsafe_offset=0].copy())

# =============================================================================
# Benchmarks
# =============================================================================

# Ejecuta un benchmark en modo `mode` durante `duration_sec` segundos.
# Raises: Error si el kernel rechaza la petición.
def benchmark_run(
    handle: TuxWarpHandle, mode: BenchmarkMode, duration_sec: UInt32
) raises -> Metrics:
    return _benchmark_run(handle, mode, duration_sec, 0, False)

# Variante multi-hilo: `threads` (0 => el kernel elige; se acota a 16).
def benchmark_run_ex(
    handle: TuxWarpHandle,
    mode: BenchmarkMode,
    duration_sec: UInt32,
    threads: UInt32,
) raises -> Metrics:
    return _benchmark_run(handle, mode, duration_sec, threads, True)

# Implementación común de `benchmark_run` / `benchmark_run_ex`.
def _benchmark_run(
    handle: TuxWarpHandle,
    mode: BenchmarkMode,
    duration_sec: UInt32,
    threads: UInt32,
    use_threads: Bool,
) raises -> Metrics:
    if not handle.is_valid():
        raise Error("benchmark sobre handle inválido")
    comptime assert size_of[Metrics]() == METRICS_SIZE_BYTES, (
        "Metrics no coincide con sizeof(metrics_t)"
    )

    var slot = stack_allocation[1, Metrics, alignment=CACHE_LINE_BYTES]()
    # El ABI solo exporta `benchmark_run_ex` (no existe `benchmark_run` en la .so);
    # el modo mono-hilo se obtiene con threads=1.
    var eff_threads = threads if use_threads else UInt32(1)
    var status = FrameworkStatus(
        external_call["benchmark_run_ex", Int32](
            handle._opaque(), mode, duration_sec, eff_threads, slot
        )
    )
    if status.is_error():
        raise Error("benchmark " + mode.name() + " falló: " + status.name())
    return slot[unsafe_offset=0].copy()

# Imprime un informe de métricas formateado por el kernel C.
def metrics_report(metrics: Metrics) -> FrameworkStatus:
    var slot = stack_allocation[1, Metrics, alignment=CACHE_LINE_BYTES]()
    slot[unsafe_offset=0] = metrics.copy()
    return FrameworkStatus(external_call["metrics_report", Int32](slot))

# =============================================================================
# Consultas de plataforma y ABI
# =============================================================================

# Contador de ciclos del TSC / PMCCNTR (medida de latencia sin syscalls).
def get_cycles() -> UInt64:
    return external_call["get_cycles", UInt64]()

# Reloj monótono en nanosegundos (CLOCK_MONOTONIC / clock_gettime).
def get_timestamp_ns() -> UInt64:
    return external_call["get_timestamp_ns", UInt64]()

# Detecta la plataforma de ejecución según /proc/cpuinfo o la arquitectura.
def detect_platform() -> Platform:
    return Platform(external_call["detect_platform", Int32]())

# Versión numérica del ABI (0x000100 en v0.1.0).
def abi_version() -> UInt32:
    return external_call["abi_version", UInt32]()

# Versión textual del ABI (p. ej. "0.1.0").
def abi_version_string() -> String:
    var ptr = external_call["abi_version_string", Pointer[c_char, ImmutAnyOrigin]]()
    var text = CStringSpan(unsafe_from_ptr=ptr)
    return String(unsafe_from_utf8=text.as_bytes())

# =============================================================================
# Utilidades internas
# =============================================================================

# Restringe un entero a [low, high] sin dependencias adicionales.
def clamp_int(value: Int, low: Int, high: Int) -> Int:
    if value < low:
        return low
    if value > high:
        return high
    return value
