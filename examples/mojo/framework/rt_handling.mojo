# =============================================================================
# RT Handling — Capa FFI real sobre `libtuxwarp.so` (símbolos de instrumentación)
#
# Cubre las primitivas de tiempo real de `include/api/rt.h`:
#   - RT-6: histograma de latencia (`hist_*`) para WCET/percentiles MEDIDOS.
#   - RS-4: watchdog software por heartbeat (`watchdog_*`) y watchdog de
#           hardware `/dev/watchdog` (`watchdog_hw_*`).
#   - RT-8: fuente de tick periódico por `timerfd` (`tick_*`), sin busy-wait.
#
# Diseño determinista:
#   * Sin asignación dinámica: los espejos de structs C los reserva el llamador
#     con `stack_allocation` (setup) y se pasan por `MutPointer`; la ruta
#     caliente no reserva memoria.
#   * Los espejos respetan el layout ABI exacto de C, con relleno explícito y
#     verificación `comptime assert` en `_assert_abi_layouts()`.
#   * Los parámetros declarados `const` en C se reciben igualmente como
#     `MutPointer` (Mojo no distingue constness en la frontera FFI); la
#     constness queda documentada en cada función.
#
# Sintaxis verificada contra Mojo 1.2.0: `def`/`var`/`comptime`, `EnumLike`,
# `external_call["simbolo", RetType](args)`, `NoneType` para `void`.
# =============================================================================

from std.ffi import external_call
from std.memory import MutPointer
from std.origin import MutOrigin
from std.sys import size_of

from framework_types import FrameworkStatus

# =============================================================================
# Constantes ABI (espejo de rt.h)
# =============================================================================

# Número de buckets del histograma (`HIST_BUCKETS`).
comptime HIST_BUCKETS = 64

# Tamaños ABI verificados en tiempo de compilación (sondeados con la .so real).
comptime HIST_SIZE_BYTES = 1096
comptime WATCHDOG_SIZE_BYTES = 16
comptime WATCHDOG_HW_SIZE_BYTES = 12
comptime TICK_SIZE_BYTES = 16

# =============================================================================
# Espejos ABI de structs C
# =============================================================================

# Espejo exacto de `hist_t` (1096 bytes). `prefix_sum_valid` (bool) va seguido
# de 7 bytes de relleno hasta el `uint64_t bucket_recip` alineado a 8.
@fieldwise_init
struct Hist(Copyable, Movable):
    # Ancho de bucket en nanosegundos
    var bucket_ns: UInt64
    # Contadores por bucket
    var buckets: Array[UInt64, HIST_BUCKETS]
    # Prefix-sum incremental para búsqueda de percentil O(log n)
    var prefix_sum: Array[UInt64, HIST_BUCKETS]
    # Número de muestras registradas
    var count: UInt64
    # Suma total de latencias (ns)
    var sum_ns: UInt64
    # Suma de cuadrados (ns^2)
    var sum_sq_ns: UInt64
    # Mínimo observado (ns)
    var min_ns: UInt64
    # Máximo observado (ns)
    var max_ns: UInt64
    # Muestras por encima del rango cubierto
    var overflow: UInt64
    # La cache de prefix-sum es válida
    var prefix_sum_valid: Bool
    # Relleno hasta `bucket_recip` (offset 1088)
    var _pad0: Array[UInt8, 7]
    # Recíproco de `bucket_ns` para evitar idiv
    var bucket_recip: UInt64

    def __init__(out self):
        self.bucket_ns = 0
        self.buckets = Array[UInt64, HIST_BUCKETS](fill=UInt64(0))
        self.prefix_sum = Array[UInt64, HIST_BUCKETS](fill=UInt64(0))
        self.count = 0
        self.sum_ns = 0
        self.sum_sq_ns = 0
        self.min_ns = 0
        self.max_ns = 0
        self.overflow = 0
        self.prefix_sum_valid = False
        self._pad0 = Array[UInt8, 7](fill=UInt8(0))
        self.bucket_recip = 0

# Espejo exacto de `watchdog_t` (16 bytes). `_Atomic uint64_t` tiene el mismo
# tamaño y alineación que `uint64_t`, por lo que se modela como `UInt64`.
@fieldwise_init
struct Watchdog(Copyable, Movable):
    # Timestamp del último kick (`_Atomic`)
    var last_kick_ns: UInt64
    # Timeout configurado (ns)
    var timeout_ns: UInt64

    def __init__(out self):
        self.last_kick_ns = 0
        self.timeout_ns = 0

# Espejo exacto de `watchdog_hw_t` (12 bytes): int + uint32 + bool + 3 de relleno.
@fieldwise_init
struct WatchdogHw(Copyable, Movable):
    # fd de /dev/watchdog (-1 si cerrado)
    var fd: Int32
    # Timeout efectivo en segundos
    var timeout_s: UInt32
    # true mientras el hardware esté armado
    var armed: Bool
    # Relleno hasta el tamaño del struct (12 bytes)
    var _pad0: Array[UInt8, 3]

    def __init__(out self):
        self.fd = -1
        self.timeout_s = 0
        self.armed = False
        self._pad0 = Array[UInt8, 3](fill=UInt8(0))

# Espejo exacto de `tick_t` (16 bytes): int + 4 relleno + uint64.
@fieldwise_init
struct Tick(Copyable, Movable):
    # fd del timerfd (-1 si cerrado)
    var fd: Int32
    # Relleno hasta `period_ns` (offset 8)
    var _pad0: Array[UInt8, 4]
    # Periodo del tick en nanosegundos
    var period_ns: UInt64

    def __init__(out self):
        self.fd = -1
        self._pad0 = Array[UInt8, 4](fill=UInt8(0))
        self.period_ns = 0

# =============================================================================
# RT-6: histograma de latencia (`hist_*`)
# =============================================================================

# Inicializa el histograma con un ancho de bucket de `bucket_ns`.
# C: `void hist_init(hist_t*, uint64_t)`.
def hist_init[origin: MutOrigin](
    hist: MutPointer[Hist, origin], bucket_ns: UInt64
):
    external_call["hist_init", NoneType](hist, bucket_ns)

# Reinicia el histograma conservando el ancho de bucket.
# C: `void hist_reset(hist_t*)`.
def hist_reset[origin: MutOrigin](hist: MutPointer[Hist, origin]):
    external_call["hist_reset", NoneType](hist)

# Registra una muestra de latencia (ns) y actualiza la cache de prefix-sum.
# C: `void hist_record(hist_t*, uint64_t)`.
def hist_record[origin: MutOrigin](
    hist: MutPointer[Hist, origin], latency_ns: UInt64
):
    external_call["hist_record", NoneType](hist, latency_ns)

# Número de muestras registradas. C: `uint64_t hist_count(const hist_t*)`.
def hist_count[origin: MutOrigin](hist: MutPointer[Hist, origin]) -> UInt64:
    return external_call["hist_count", UInt64](hist)

# Media de latencia (ns). C: `uint64_t hist_mean_ns(const hist_t*)`.
def hist_mean_ns[origin: MutOrigin](hist: MutPointer[Hist, origin]) -> UInt64:
    return external_call["hist_mean_ns", UInt64](hist)

# Desviación estándar de latencia (ns). C: `uint64_t hist_stddev_ns(const hist_t*)`.
def hist_stddev_ns[
    origin: MutOrigin
](hist: MutPointer[Hist, origin]) -> UInt64:
    return external_call["hist_stddev_ns", UInt64](hist)

# Percentil `p` en [0,1] de latencia (ns). C: `uint64_t hist_percentile_ns(hist_t*, double)`
# (recibe el histograma como mutable porque puede recalcular la prefix-sum).
def hist_percentile_ns[
    origin: MutOrigin
](hist: MutPointer[Hist, origin], p: Float64) -> UInt64:
    return external_call["hist_percentile_ns", UInt64](hist, p)

# Peor caso observado (ns). C: `uint64_t hist_wcet_ns(const hist_t*)`.
def hist_wcet_ns[origin: MutOrigin](hist: MutPointer[Hist, origin]) -> UInt64:
    return external_call["hist_wcet_ns", UInt64](hist)

# Mejor caso observado (ns). C: `uint64_t hist_best_ns(const hist_t*)`.
def hist_best_ns[origin: MutOrigin](hist: MutPointer[Hist, origin]) -> UInt64:
    return external_call["hist_best_ns", UInt64](hist)

# Imprime el histograma con una etiqueta. C: `void hist_print(const hist_t*, const char*)`.
def hist_print[origin: MutOrigin](
    hist: MutPointer[Hist, origin], label: String
):
    var c_label = label
    external_call["hist_print", NoneType](hist, c_label.as_c_string_span())

# =============================================================================
# RS-4: watchdog software y de hardware
# =============================================================================

# Arma el watchdog software con `timeout_ns`. C: `status_t watchdog_init(watchdog_t*, uint64_t)`.
def watchdog_init[origin: MutOrigin](
    wd: MutPointer[Watchdog, origin], timeout_ns: UInt64
) -> FrameworkStatus:
    return FrameworkStatus(external_call["watchdog_init", Int32](wd, timeout_ns))

# Reinicia el heartbeat. C: `void watchdog_kick(watchdog_t*)`.
def watchdog_kick[origin: MutOrigin](wd: MutPointer[Watchdog, origin]):
    external_call["watchdog_kick", NoneType](wd)

# true si transcurrió `timeout_ns` sin kick. C: `bool watchdog_expired(const watchdog_t*)`.
def watchdog_expired[origin: MutOrigin](wd: MutPointer[Watchdog, origin]) -> Bool:
    return external_call["watchdog_expired", Bool](wd)

# Tiempo transcurrido desde el último kick (ns). C: `uint64_t watchdog_elapsed_ns(const watchdog_t*)`.
def watchdog_elapsed_ns[
    origin: MutOrigin
](wd: MutPointer[Watchdog, origin]) -> UInt64:
    return external_call["watchdog_elapsed_ns", UInt64](wd)

# Libera el watchdog software. C: `void watchdog_destroy(watchdog_t*)`.
def watchdog_destroy[origin: MutOrigin](wd: MutPointer[Watchdog, origin]):
    external_call["watchdog_destroy", NoneType](wd)

# ¿Existe /dev/watchdog accesible? C: `bool watchdog_hw_available(void)`.
def watchdog_hw_available() -> Bool:
    return external_call["watchdog_hw_available", Bool]()

# Arma el watchdog de hardware. Al abrir queda ARMADO: hay que llamar a
# `watchdog_hw_pet()` antes del timeout. C: `status_t watchdog_hw_open(watchdog_hw_t*, uint64_t)`.
# WCET: syscall `open` (~µs); uso en hilo de supervisión, nunca en el lazo de datos.
def watchdog_hw_open[origin: MutOrigin](
    wd: MutPointer[WatchdogHw, origin], timeout_ns: UInt64
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["watchdog_hw_open", Int32](wd, timeout_ns)
    )

# Alimenta el watchdog de hardware (escritura de 1 byte). C: `status_t watchdog_hw_pet(watchdog_hw_t*)`.
def watchdog_hw_pet[
    origin: MutOrigin
](wd: MutPointer[WatchdogHw, origin]) -> FrameworkStatus:
    return FrameworkStatus(external_call["watchdog_hw_pet", Int32](wd))

# Cierra el watchdog de hardware. Con `disarm=true` intenta la "magic close" ('V').
# C: `status_t watchdog_hw_close(watchdog_hw_t*, bool)`.
def watchdog_hw_close[origin: MutOrigin](
    wd: MutPointer[WatchdogHw, origin], disarm: Bool
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["watchdog_hw_close", Int32](wd, disarm)
    )

# =============================================================================
# RT-8: tick periódico por timerfd
# =============================================================================

# Crea el timerfd con el periodo dado. C: `status_t tick_init(tick_t*, uint64_t)`.
def tick_init[origin: MutOrigin](
    tick: MutPointer[Tick, origin], period_ns: UInt64
) -> FrameworkStatus:
    return FrameworkStatus(external_call["tick_init", Int32](tick, period_ns))

# fd subyacente del timerfd. C: `int tick_fd(const tick_t*)`.
def tick_fd[origin: MutOrigin](tick: MutPointer[Tick, origin]) -> Int32:
    return external_call["tick_fd", Int32](tick)

# Bloquea hasta el siguiente tick; devuelve nº de expiraciones o -1 en error.
# C: `int tick_wait(tick_t*)`.
def tick_wait[origin: MutOrigin](tick: MutPointer[Tick, origin]) -> Int32:
    return external_call["tick_wait", Int32](tick)

# Destruye el timerfd. C: `void tick_destroy(tick_t*)`.
def tick_destroy[origin: MutOrigin](tick: MutPointer[Tick, origin]):
    external_call["tick_destroy", NoneType](tick)

# =============================================================================
# Sonda de verificación del layout ABI
# =============================================================================

# Verifica en tiempo de compilación que los espejos coinciden con sizeof() de C.
def _assert_abi_layouts():
    comptime assert size_of[Hist]() == HIST_SIZE_BYTES, (
        "Hist no coincide con sizeof(hist_t) == 1096"
    )
    comptime assert size_of[Watchdog]() == WATCHDOG_SIZE_BYTES, (
        "Watchdog no coincide con sizeof(watchdog_t) == 16"
    )
    comptime assert size_of[WatchdogHw]() == WATCHDOG_HW_SIZE_BYTES, (
        "WatchdogHw no coincide con sizeof(watchdog_hw_t) == 12"
    )
    comptime assert size_of[Tick]() == TICK_SIZE_BYTES, (
        "Tick no coincide con sizeof(tick_t) == 16"
    )
