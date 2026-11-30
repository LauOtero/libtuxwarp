# =============================================================================
# Observability Wrapper — Capa FFI real sobre `libtuxwarp.so` (dominio F6)
#
# Enlaza DIRECTAMENTE con los símbolos exportados por `libtuxwarp.so.0.1.0`:
#   - OB-2: contadores atómicos de runtime (`counters_init/add/reset/print`).
#   - OB-1: trazas de baja sobrecarga vía ftrace `trace_marker`
#           (`trace_init/mark/destroy`).
#   - OB-4: autotest de colas lock-free (`selftest_bounded_queue`, `selftest_ring`),
#           con detección de pérdidas y duplicados.
#
# Diseño determinista:
#   * Sin asignación dinámica en la ruta caliente: los espejos de structs C los
#     reserva el llamador con `stack_allocation` (setup) y se pasan por
#     `MutPointer`. Ni el contador ni la marca de traza reservan memoria.
#   * Los espejos respetan el layout ABI exacto de C, con relleno explícito y
#     verificación `comptime assert` en `_assert_abi_layouts()`.
#   * `counters_add` toma un puntero a un CAMPO de `counters_t`
#     (`_Atomic uint64_t*`); se expone `counters_field()` para derivarlo sin
#     exponer orígenes en un campo de struct.
#
# Sintaxis verificada contra Mojo 1.2.0: `def`/`var`/`comptime`,
# `external_call["simbolo", RetType](args)`, `NoneType` para `void`,
# `MutPointer` + `unsafe_offset=`.
# =============================================================================

from std.ffi import external_call
from std.memory import MutPointer
from std.origin import MutAnyOrigin, MutOrigin
from std.sys import size_of

from framework_types import FrameworkStatus

# =============================================================================
# Constantes ABI (espejo de obs.h) y tamaños sondeados de la .so real
# =============================================================================

# `sizeof(counters_t)` en la ABI: 5 contadores atómicos de 64 bits.
comptime COUNTERS_SIZE_BYTES = 40
# `sizeof(trace_t)`: `int fd` (4) + `bool active` (1) + 3 de relleno.
comptime TRACE_SIZE_BYTES = 8
# `sizeof(lockfree_stats_t)`: 4 contadores de 64 bits.
comptime LOCKFREE_STATS_SIZE_BYTES = 32

# Desplazamientos de los campos atómicos de `counters_t` (todos uint64).
comptime COUNTER_FIELD_PUBLISHED = 0
comptime COUNTER_FIELD_CONSUMED = 8
comptime COUNTER_FIELD_DROPPED = 16
comptime COUNTER_FIELD_ERRORS = 24
comptime COUNTER_FIELD_FORWARDED = 32

# =============================================================================
# Espejos ABI de structs C
# =============================================================================

# Espejo exacto de `counters_t` (40 bytes): cinco `_Atomic uint64_t` contiguos.
# El orden importa porque `counters_add` recibe el puntero a uno de ellos.
@fieldwise_init
struct Counters(Copyable, Movable):
    # Tramas/eventos publicados
    var published: UInt64
    # Elementos consumidos
    var consumed: UInt64
    # Elementos descartados (backpressure)
    var dropped: UInt64
    # Errores contabilizados
    var errors: UInt64
    # Elementos reenviados/forwarded
    var forwarded: UInt64

    def __init__(out self):
        self.published = 0
        self.consumed = 0
        self.dropped = 0
        self.errors = 0
        self.forwarded = 0

# Espejo exacto de `trace_t` (8 bytes): descriptor del `trace_marker` ftrace.
@fieldwise_init
struct Trace(Copyable, Movable):
    # fd del fichero `trace_marker` (-1 cuando no está abierto)
    var fd: Int32
    # True si la traza está activa
    var active: Bool
    # Relleno hasta 8 bytes (ABI C)
    var _pad0: Array[UInt8, 3]

    def __init__(out self):
        self.fd = -1
        self.active = False
        self._pad0 = Array[UInt8, 3](fill=UInt8(0))

# Espejo exacto de `lockfree_stats_t` (32 bytes): resultado del autotest OB-4.
@fieldwise_init
struct LockfreeStats(Copyable, Movable):
    # Elementos producidos
    var produced: UInt64
    # Elementos consumidos
    var consumed: UInt64
    # Elementos recibidos más de una vez
    var duplicates: UInt64
    # Elementos nunca recibidos
    var lost: UInt64

    def __init__(out self):
        self.produced = 0
        self.consumed = 0
        self.duplicates = 0
        self.lost = 0

    # True si el autotest no detectó ni pérdidas ni duplicados.
    def is_clean(self) -> Bool:
        return self.duplicates == 0 and self.lost == 0

# =============================================================================
# OB-2: contadores atómicos de runtime
# =============================================================================

# Inicializa (pone a cero) los cinco contadores.
def counters_init[o: MutOrigin](c: MutPointer[Counters, o]):
    external_call["counters_init", NoneType](c)

# Deriva el puntero al campo atómico de `counters_t` situado en `field_offset`.
# `field_offset` debe ser uno de los `COUNTER_FIELD_*`. El resultado usa
# `MutAnyOrigin` para que el compilador no lo considere un alias mutable de `c`
# (la dirección deriva de `c`, pero el subobjeto es disjunto y el llamador C
# solo accede atómicamente a ese campo).
def counters_field[
    o: MutOrigin
](c: MutPointer[Counters, o], field_offset: Int) -> MutPointer[UInt64, MutAnyOrigin]:
    return MutPointer[UInt64, MutAnyOrigin](
        unsafe_from_address=Int(c) + field_offset
    )

# Suma `delta` al campo `field_offset` de forma atómica (`counters_add`).
def counters_add[
    o: MutOrigin
](c: MutPointer[Counters, o], field_offset: Int, delta: UInt64):
    external_call["counters_add", NoneType](
        c, counters_field(c, field_offset), delta
    )

# Pone a cero todos los contadores.
def counters_reset[o: MutOrigin](c: MutPointer[Counters, o]):
    external_call["counters_reset", NoneType](c)

# Imprime los contadores con una etiqueta (lo formatea el propio C en stdout).
def counters_print[o: MutOrigin](c: MutPointer[Counters, o], label: String):
    var c_label = label
    external_call["counters_print", NoneType](c, c_label.as_c_string_span())

# =============================================================================
# OB-1: trazas de baja sobrecarga (ftrace `trace_marker`)
# =============================================================================

# Abre el `trace_marker` de ftrace si el kernel/permiso lo permite.
# Devuelve SUCCESS incluso si la traza no queda activa (degradación limpia).
def trace_init[o: MutOrigin](t: MutPointer[Trace, o]) -> FrameworkStatus:
    return FrameworkStatus(external_call["trace_init", Int32](t))

# Escribe una marca (no-op si no hay traza activa). Devuelve los bytes escritos.
def trace_mark[o: MutOrigin](t: MutPointer[Trace, o], msg: String) -> Int32:
    var c_msg = msg
    return external_call["trace_mark", Int32](t, c_msg.as_c_string_span())

# Cierra el `trace_marker` (idempotente).
def trace_destroy[o: MutOrigin](t: MutPointer[Trace, o]):
    external_call["trace_destroy", NoneType](t)

# =============================================================================
# OB-4: autotest de colas lock-free
# =============================================================================

# Fuzzing concurrente de la cola acotada: `producers`×`consumers` sobre `total`
# elementos únicos. Escribe el veredicto en `out_stats`.
def selftest_bounded_queue[
    o: MutOrigin
](
    producers: UInt32,
    consumers: UInt32,
    total: UInt64,
    out_stats: MutPointer[LockfreeStats, o],
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["selftest_bounded_queue", Int32](
            producers, consumers, total, out_stats
        )
    )

# Igual para el ring SPSC (1 productor, 1 consumidor).
def selftest_ring[
    o: MutOrigin
](total: UInt64, out_stats: MutPointer[LockfreeStats, o]) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["selftest_ring", Int32](total, out_stats)
    )

# =============================================================================
# Sonda de layout ABI (verificada en tiempo de compilación)
# =============================================================================

# Comprueba que los espejos Mojo coinciden con `sizeof` de los structs C.
def _assert_abi_layouts():
    comptime assert size_of[Counters]() == COUNTERS_SIZE_BYTES, (
        "Counters != sizeof(counters_t)"
    )
    comptime assert size_of[Trace]() == TRACE_SIZE_BYTES, (
        "Trace != sizeof(trace_t)"
    )
    comptime assert size_of[LockfreeStats]() == LOCKFREE_STATS_SIZE_BYTES, (
        "LockfreeStats != sizeof(lockfree_stats_t)"
    )
