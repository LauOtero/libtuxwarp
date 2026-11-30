# =============================================================================
# SIRC Wrapper — Capa FFI real sobre `libtuxwarp.so` (símbolos `tuxwarp_sirc_*`)
#
# Transporte unificado multi-NIC (SIRC = Scalable Interconnect / NIC Routing
# Core) implementado en `transport.c`, contra los símbolos reales exportados:
#   - ciclo de vida multi-NIC: `create_multi` / `destroy_multi`;
#   - adaptadores: `get_adapter`, `activate_adapter`, `deactivate_adapter`;
#   - E/S balanceada: `send_multi`, `recv_multi`, `send_multi_priority`;
#   - salud y failover: `update_multi_health`, `reset_multi_health`,
#     `get_multi_stats`, `trigger_failover`, `prepare_failover`,
#     `is_failover_ready`, `failover_to_interface`;
#   - balanceo: `set_load_balance_algo`, `get_aggregate_stats`;
#   - registro de transportes: `register_ethertux` / `register_ethercat`.
#
# Diseño determinista:
#   * Sin asignación dinámica: los espejos de structs C se reservan con
#     `stack_allocation` y se pasan por `MutPointer`.
#   * Los espejos respetan el layout ABI exacto de C (ver `_assert_abi_layouts`).
#   * Los handles opacos (`tuxwarp_sirc_t*`, `tuxwarp_transport_adapter_t*`) se
#     guardan como dirección cruda (`UInt64`) y se reconstruyen solo en la
#     frontera FFI (un campo de struct no puede exponer orígenes).
#   * `tuxwarp_err_t` NO coincide con `status_t`: se modela con `SircStatus`
#     (0 == OK, negativo == código de error), cuyo `name()` reconoce tanto los
#     códigos base (-1..-12) como los extendidos (-1000..-1029).
#
# Sintaxis verificada contra Mojo 1.2.0: `def`/`var`/`comptime`, `EnumLike`,
# `external_call["simbolo", RetType](args)`, `NoneType` para `void`,
# `MutPointer` + `unsafe_offset=`.
# =============================================================================

from std.ffi import c_char, external_call
from std.memory import MutPointer, stack_allocation
from std.origin import MutAnyOrigin, MutOrigin
from std.sys import size_of

# =============================================================================
# Constantes ABI (espejo de transport.h)
# =============================================================================

# Máximo de adaptadores simultáneos (`TUXWARP_MAX_ADAPTERS`).
comptime TUXWARP_MAX_ADAPTERS = 16

# Tamaños ABI sondeados con la .so real.
comptime SIRC_MULTI_NIC_CONFIG_SIZE_BYTES = 48
comptime HEALTH_STATS_SIZE_BYTES = 88
comptime AGGREGATE_STATS_SIZE_BYTES = 56
comptime ADAPTER_CONFIG_SIZE_BYTES = 64

# =============================================================================
# Enumeraciones del ABI (contiguas 0..N -> `EnumLike`)
# =============================================================================

# Tipo de transporte (`tuxwarp_transport_type_t`).
@fieldwise_init
struct TransportType(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime USB = Self(0)
    comptime UART = Self(1)
    comptime CAN = Self(2)
    comptime ETHERCAT = Self(3)
    comptime SPI = Self(4)
    comptime I2C = Self(5)
    comptime ETHERTUX = Self(6)

    comptime _enum_case_names = ParameterList.of[
        "USB".value,
        "UART".value,
        "CAN".value,
        "ETHERCAT".value,
        "SPI".value,
        "I2C".value,
        "ETHERTUX".value,
    ].values
    comptime _enum_case_types = TypeList.splat[7, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:false
        "ROUND_ROBIN".value,
        "WEIGHTED".value,
        "RATE_BASED".value,
        "ADAPTIVE".value,
        "LEAST_LATENCY".value,
        "QPOLICY".value,
    ].values
    comptime _enum_case_types = TypeList.splat[6, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "LoadBalanceAlgo no tiene payload"

# Prioridad de NIC (`tuxwarp_nic_priority_t`).
@fieldwise_init
struct NicPriority(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime CRITICAL = Self(0)
    comptime HIGH = Self(1)
    comptime NORMAL = Self(2)
    comptime LOW = Self(3)
    comptime BACKGROUND = Self(4)

    comptime _enum_case_names = ParameterList.of[
        "CRITICAL".value,
        "HIGH".value,
        "NORMAL".value,
        "LOW".value,
        "BACKGROUND".value,
    ].values
    comptime _enum_case_types = TypeList.splat[5, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "NicPriority no tiene payload"

# Modo de operación del adaptador (`tuxwarp_nic_mode_t`).
@fieldwise_init
struct NicMode(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime MASTER = Self(0)
    comptime SLAVE = Self(1)

    comptime _enum_case_names = ParameterList.of[
        "MASTER".value, "SLAVE".value
    ].values
    comptime _enum_case_types = TypeList.splat[2, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "NicMode no tiene payload"

# =============================================================================
# Estado de retorno del SIRC (`tuxwarp_err_t`)
# =============================================================================

# `tuxwarp_err_t` es un dominio DISTINTO de `status_t`: 0 == OK y negativo ==
# error, con códigos base (-1..-12) y extendidos (-1000..-1029). Se modela como
# struct plano (no `EnumLike`) porque los discriminantes no son contiguos y un
# valor desconocido NUNCA debe confundirse con OK.
@fieldwise_init
struct SircStatus(Copyable, Movable, TrivialRegisterPassable):
    var value: Int32

    def is_success(self) -> Bool:
        return self.value == 0

    def is_error(self) -> Bool:
        return self.value != 0

    # Cadena legible del código de error (para logs estructurados).
    def name(self) -> String:
        if self.value == 0:
            return "OK"
        elif self.value == -1:
            return "ERR_NOMEM"
        elif self.value == -2:
            return "ERR_INVAL"
        elif self.value == -3:
            return "ERR_NOENT"
        elif self.value == -4:
            return "ERR_EXIST"
        elif self.value == -5:
            return "ERR_BUSY"
        elif self.value == -6:
            return "ERR_AGAIN"
        elif self.value == -7:
            return "ERR_NOSYS"
        elif self.value == -8:
            return "ERR_PERM"
        elif self.value == -9:
            return "ERR_IO"
        elif self.value == -10:
            return "ERR_TIMEDOUT"
        elif self.value == -11:
            return "ERR_PROTO"
        elif self.value == -12:
            return "ERR_OVERFLOW"
        elif self.value == -1000:
            return "ERR_NOT_INITIALIZED"
        elif self.value == -1001:
            return "ERR_ALREADY_RUNNING"
        elif self.value == -1002:
            return "ERR_CONFIG_INVALID"
        elif self.value == -1003:
            return "ERR_HARDWARE_FAULT"
        elif self.value == -1004:
            return "ERR_RT_VIOLATION"
        elif self.value == -1005:
            return "ERR_SYNC_LOST"
        elif self.value == -1006:
            return "ERR_PLUGIN_LOAD"
        elif self.value == -1007:
            return "ERR_PLUGIN_API_MISMATCH"
        elif self.value == -1028:
            return "ERR_BACKPRESSURE"
        elif self.value == -1029:
            return "ERR_DROPPED"
        return String("ERR_UNKNOWN(", self.value, ")")

# =============================================================================
# Handles opacos
# =============================================================================

# Envuelve `tuxwarp_sirc_t*` como dirección cruda.
struct SircHandle(Movable):
    var raw: UInt64

    def __init__(out self):
        self.raw = 0

    def __init__(out self, raw: UInt64):
        self.raw = raw

    def is_valid(self) -> Bool:
        return self.raw != 0

    def _opaque(self) -> MutPointer[NoneType, MutAnyOrigin]:
        return MutPointer[NoneType, MutAnyOrigin](
            unsafe_from_address=Int(self.raw)
        )

# Envuelve `tuxwarp_transport_adapter_t*` como dirección cruda.
struct AdapterHandle(Movable):
    var raw: UInt64

    def __init__(out self):
        self.raw = 0

    def __init__(out self, raw: UInt64):
        self.raw = raw

    def is_valid(self) -> Bool:
        return self.raw != 0

    def _opaque(self) -> MutPointer[NoneType, MutAnyOrigin]:
        return MutPointer[NoneType, MutAnyOrigin](
            unsafe_from_address=Int(self.raw)
        )

# =============================================================================
# Espejos ABI de structs C
# =============================================================================

# Espejo exacto de `tuxwarp_sirc_multi_nic_config_t` (48 bytes).
@fieldwise_init
struct SircMultiNicConfig(Copyable, Movable):
    # Máximo de adaptadores simultáneos
    var max_adapters: UInt32
    # Algoritmo de balanceo de carga
    var load_balance_algo: LoadBalanceAlgo
    # Habilitar balanceo automático
    var enable_load_balancing: Bool
    # Habilitar failover automático
    var enable_failover: Bool
    # Relleno hasta `health_check_interval_ns` (offset 16)
    var _pad0: Array[UInt8, 6]
    # Intervalo de comprobación de salud (ns)
    var health_check_interval_ns: UInt64
    # Umbral de error rate para degradar (0.0-1.0)
    var health_threshold_error_rate: Float64
    # Fallos consecutivos para marcar DOWN
    var failure_threshold: UInt32
    # Tiempo de espera antes de reintentar (ms)
    var recovery_timeout_ms: UInt32
    # Prioridad global (0 = más alta)
    var priority: UInt32
    # Relleno hasta 48 bytes
    var _pad1: Array[UInt8, 4]

    def __init__(out self):
        self.max_adapters = UInt32(TUXWARP_MAX_ADAPTERS)
        self.load_balance_algo = LoadBalanceAlgo.ADAPTIVE
        self.enable_load_balancing = True
        self.enable_failover = True
        self._pad0 = Array[UInt8, 6](fill=UInt8(0))
        self.health_check_interval_ns = 1_000_000_000
        self.health_threshold_error_rate = 0.1
        self.failure_threshold = 3
        self.recovery_timeout_ms = 1000
        self.priority = 0
        self._pad1 = Array[UInt8, 4](fill=UInt8(0))

# Espejo exacto de `tuxwarp_health_stats_t` (88 bytes).
@fieldwise_init
struct HealthStats(Copyable, Movable):
    var last_success_ns: UInt64
    var last_failure_ns: UInt64
    var last_latency_ns: UInt64
    var last_state_change_ns: UInt64
    var consecutive_failures: UInt32
    var consecutive_successes: UInt32
    var error_rate: Float64
    var avg_latency_ns: Float64
    var throughput_mbps: Float64
    # Estado del circuit breaker (0=CLOSED, 1=OPEN, 2=HALF_OPEN)
    var cb_state: UInt32
    var packet_sent: UInt32
    var packet_received: UInt32
    var packet_dropped: UInt32
    var seq_counter: UInt32
    var _pad0: Array[UInt8, 4]

    def __init__(out self):
        self.last_success_ns = 0
        self.last_failure_ns = 0
        self.last_latency_ns = 0
        self.last_state_change_ns = 0
        self.consecutive_failures = 0
        self.consecutive_successes = 0
        self.error_rate = 0.0
        self.avg_latency_ns = 0.0
        self.throughput_mbps = 0.0
        self.cb_state = 0
        self.packet_sent = 0
        self.packet_received = 0
        self.packet_dropped = 0
        self.seq_counter = 0
        self._pad0 = Array[UInt8, 4](fill=UInt8(0))

# Espejo exacto de `tuxwarp_multi_nic_aggregate_stats_t` (56 bytes).
@fieldwise_init
struct AggregateStats(Copyable, Movable):
    var avg_latency_ns: Float64
    var stddev_latency_ns: Float64
    var error_rate: Float64
    var throughput_mbps: Float64
    var packet_loss_estimate: UInt64
    var circuit_breaker_tripped: Bool
    var degraded: Bool
    var effective_priority: Int8
    var _pad0: Array[UInt8, 1]
    var latency_percentile_99: UInt32
    var last_adaptation_ns: UInt64

    def __init__(out self):
        self.avg_latency_ns = 0.0
        self.stddev_latency_ns = 0.0
        self.error_rate = 0.0
        self.throughput_mbps = 0.0
        self.packet_loss_estimate = 0
        self.circuit_breaker_tripped = False
        self.degraded = False
        self.effective_priority = 0
        self._pad0 = Array[UInt8, 1](fill=UInt8(0))
        self.latency_percentile_99 = 0
        self.last_adaptation_ns = 0

# Espejo exacto de `tuxwarp_transport_adapter_config_t` (64 bytes). Los campos
# `const char*` se guardan como direcciones crudas (`UInt64`); se rellenan con
# `sirc_register_ethertux`/`sirc_register_ethercat`, que mantienen vivas las
# cadenas C durante la llamada.
@fieldwise_init
struct AdapterConfig(Copyable, Movable):
    var type: TransportType
    var _pad0: Array[UInt8, 4]
    # Ruta del dispositivo (char* como dirección cruda)
    var device_path: UInt64
    var baudrate: UInt32
    var bitrate: UInt32
    var flow_control: Bool
    var enable_failover: Bool
    var _pad1: Array[UInt8, 2]
    var fallback_type: TransportType
    # Dispositivo de fallback (char* como dirección cruda)
    var fallback_device: UInt64
    var enable_multi_nic: Bool
    var _pad2: Array[UInt8, 7]
    var load_balance_threshold: Float64
    var priority: UInt32
    var operation_mode: NicMode

    def __init__(out self):
        self.type = TransportType.ETHERTUX
        self._pad0 = Array[UInt8, 4](fill=UInt8(0))
        self.device_path = 0
        self.baudrate = 0
        self.bitrate = 0
        self.flow_control = False
        self.enable_failover = True
        self._pad1 = Array[UInt8, 2](fill=UInt8(0))
        self.fallback_type = TransportType.ETHERTUX
        self.fallback_device = 0
        self.enable_multi_nic = True
        self._pad2 = Array[UInt8, 7](fill=UInt8(0))
        self.load_balance_threshold = 0.1
        self.priority = 0
        self.operation_mode = NicMode.MASTER

# =============================================================================
# Ciclo de vida multi-NIC
# =============================================================================

# Crea un SIRC multi-NIC. Devuelve el status y el handle (inválido si falla).
def sirc_create_multi(
    cfg: SircMultiNicConfig,
    max_adapters: UInt64 = UInt64(TUXWARP_MAX_ADAPTERS),
) -> Tuple[SircStatus, SircHandle]:
    var cfg_slot = stack_allocation[1, SircMultiNicConfig]()
    cfg_slot[unsafe_offset=0] = cfg.copy()

    var out_slot = stack_allocation[1, UInt64]()
    out_slot[unsafe_offset=0] = 0

    var status = SircStatus(
        external_call["tuxwarp_sirc_create_multi", Int32](
            cfg_slot, max_adapters, out_slot
        )
    )
    return (status, SircHandle(out_slot[unsafe_offset=0]))

# Destruye el SIRC y libera todos sus adaptadores (idempotente).
def sirc_destroy_multi(handle: SircHandle):
    external_call["tuxwarp_sirc_destroy_multi", NoneType](handle._opaque())

# =============================================================================
# Adaptadores
# =============================================================================

# Obtiene el adaptador en `index`. Devuelve el status y el handle del adaptador.
def sirc_get_adapter(
    handle: SircHandle, index: UInt64
) -> Tuple[SircStatus, AdapterHandle]:
    var out_slot = stack_allocation[1, UInt64]()
    out_slot[unsafe_offset=0] = 0

    var status = SircStatus(
        external_call["tuxwarp_sirc_get_adapter", Int32](
            handle._opaque(), index, out_slot
        )
    )
    return (status, AdapterHandle(out_slot[unsafe_offset=0]))

# Activa el adaptador `index` (lo incluye en el balanceo).
def sirc_activate_adapter(handle: SircHandle, index: UInt64) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_activate_adapter", Int32](
            handle._opaque(), index
        )
    )

# Desactiva el adaptador `index` (lo excluye del balanceo).
def sirc_deactivate_adapter(handle: SircHandle, index: UInt64) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_deactivate_adapter", Int32](
            handle._opaque(), index
        )
    )

# =============================================================================
# E/S balanceada
# =============================================================================

# Envía `length` bytes por el adaptador más óptimo; escribe el índice usado en
# `out_used_index`.
def sirc_send_multi[d_origin: MutOrigin, o_origin: MutOrigin](
    handle: SircHandle,
    data: MutPointer[UInt8, d_origin],
    length: UInt64,
    deadline_ns: Int64,
    out_used_index: MutPointer[UInt64, o_origin],
) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_send_multi", Int32](
            handle._opaque(), data, length, deadline_ns, out_used_index
        )
    )

# Envía con prioridad QoS explícita.
def sirc_send_multi_priority[d_origin: MutOrigin, o_origin: MutOrigin](
    handle: SircHandle,
    data: MutPointer[UInt8, d_origin],
    length: UInt64,
    priority: NicPriority,
    deadline_ns: Int64,
    out_used_index: MutPointer[UInt64, o_origin],
) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_send_multi_priority", Int32](
            handle._opaque(), data, length, priority, deadline_ns, out_used_index
        )
    )

# Recibe del adaptador activo con menor latencia. `length` es entrada/salida:
# el C escribe el número de bytes recibidos en `*length`.
def sirc_recv_multi[b_origin: MutOrigin, l_origin: MutOrigin](
    handle: SircHandle,
    buf: MutPointer[UInt8, b_origin],
    length: MutPointer[UInt64, l_origin],
    deadline_ns: Int64,
) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_recv_multi", Int32](
            handle._opaque(), buf, length, deadline_ns
        )
    )

# =============================================================================
# Salud, estadísticas y failover
# =============================================================================

# Actualiza la salud de todos los adaptadores (agrega latencias/errores).
def sirc_update_multi_health(handle: SircHandle):
    external_call["tuxwarp_sirc_update_multi_health", NoneType](handle._opaque())

# Resetea los contadores de salud de todos los adaptadores.
def sirc_reset_multi_health(handle: SircHandle):
    external_call["tuxwarp_sirc_reset_multi_health", NoneType](handle._opaque())

# Registers a successful operation on `adapter` (used by the transport layer).
def sirc_update_health_success(adapter: AdapterHandle):
    external_call["tuxwarp_sirc_update_health_success", NoneType](
        adapter._opaque()
    )

# Registers a failed operation on `adapter` (used by the transport layer).
def sirc_update_health_failure(adapter: AdapterHandle):
    external_call["tuxwarp_sirc_update_health_failure", NoneType](
        adapter._opaque()
    )

# Obtiene estadísticas de salud de hasta `max_count` adaptadores; el C escribe
# el número devuelto en `out_count`.
def sirc_get_multi_stats[s_origin: MutOrigin, c_origin: MutOrigin](
    handle: SircHandle,
    out_stats: MutPointer[HealthStats, s_origin],
    max_count: UInt64,
    out_count: MutPointer[UInt64, c_origin],
) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_get_multi_stats", Int32](
            handle._opaque(), out_stats, max_count, out_count
        )
    )

# Obtiene las estadísticas agregadas para decisiones de balanceo.
def sirc_get_aggregate_stats[o: MutOrigin](
    handle: SircHandle, out_stats: MutPointer[AggregateStats, o]
) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_get_aggregate_stats", Int32](
            handle._opaque(), out_stats
        )
    )

# Pre-activa el adaptador `index` para failover ultra-rápido (warm standby).
def sirc_prepare_failover(handle: SircHandle, index: UInt64) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_prepare_failover", Int32](
            handle._opaque(), index
        )
    )

# True si el failover hacia el adaptador `index` está listo.
def sirc_is_failover_ready(handle: SircHandle, index: UInt64) -> Bool:
    return external_call["tuxwarp_sirc_is_failover_ready", Bool](
        handle._opaque(), index
    )

# Fuerza el failover hacia un tipo de transporte concreto.
def sirc_trigger_failover(handle: SircHandle, target: TransportType) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_trigger_failover", Int32](
            handle._opaque(), target
        )
    )

# Fuerza el failover hacia una interfaz por nombre.
def sirc_failover_to_interface(handle: SircHandle, ifname: String) -> SircStatus:
    var c_ifname = ifname
    return SircStatus(
        external_call["tuxwarp_sirc_failover_to_interface", Int32](
            handle._opaque(), c_ifname.as_c_string_span()
        )
    )

# Establece el transporte activo.
def sirc_set_active_transport(
    handle: SircHandle, transport: TransportType
) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_set_active_transport", Int32](
            handle._opaque(), transport
        )
    )

# =============================================================================
# Balanceo
# =============================================================================

# Reconfigura el algoritmo de balanceo en tiempo de ejecución.
def sirc_set_load_balance_algo(
    handle: SircHandle, algo: LoadBalanceAlgo
) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_set_load_balance_algo", Int32](
            handle._opaque(), algo
        )
    )

# Enumera las interfaces disponibles. El C escribe hasta `max_count` punteros a
# nombres terminados en NUL en `out_ifaces` y el número real en `out_count`.
def sirc_enumerate_interfaces[i_origin: MutOrigin, c_origin: MutOrigin](
    handle: SircHandle,
    out_ifaces: MutPointer[MutPointer[c_char, MutAnyOrigin], i_origin],
    max_count: UInt64,
    out_count: MutPointer[UInt64, c_origin],
) -> SircStatus:
    return SircStatus(
        external_call["tuxwarp_sirc_enumerate_interfaces", Int32](
            handle._opaque(), out_ifaces, max_count, out_count
        )
    )

# =============================================================================
# Registro de transportes (wrappers de conveniencia)
# =============================================================================

# Registra un adaptador EtherTux sobre la interfaz `device`.
def sirc_register_ethertux(
    handle: SircHandle, device: String, priority: UInt32 = 0
) -> SircStatus:
    var c_device = device
    var dev = c_device.as_c_string_span()
    var cfg = AdapterConfig()
    cfg.type = TransportType.ETHERTUX
    cfg.device_path = UInt64(Int(dev.ptr()))
    cfg.priority = priority
    cfg.operation_mode = NicMode.MASTER

    var slot = stack_allocation[1, AdapterConfig]()
    slot[unsafe_offset=0] = cfg.copy()
    return SircStatus(
        external_call["tuxwarp_sirc_register_ethertux", Int32](
            handle._opaque(), slot
        )
    )

# Registra un adaptador EtherCAT sobre la interfaz `device`.
def sirc_register_ethercat(
    handle: SircHandle, device: String, priority: UInt32 = 0
) -> SircStatus:
    var c_device = device
    var dev = c_device.as_c_string_span()
    var cfg = AdapterConfig()
    cfg.type = TransportType.ETHERCAT
    cfg.device_path = UInt64(Int(dev.ptr()))
    cfg.priority = priority
    cfg.operation_mode = NicMode.MASTER

    var slot = stack_allocation[1, AdapterConfig]()
    slot[unsafe_offset=0] = cfg.copy()
    return SircStatus(
        external_call["tuxwarp_sirc_register_ethercat", Int32](
            handle._opaque(), slot
        )
    )

# =============================================================================
# Sonda de layout ABI (verificada en tiempo de compilación)
# =============================================================================

# Comprueba que los espejos Mojo coinciden con `sizeof` de los structs C.
def _assert_abi_layouts():
    comptime assert (
        size_of[SircMultiNicConfig]() == SIRC_MULTI_NIC_CONFIG_SIZE_BYTES
    ), "SircMultiNicConfig != sizeof(tuxwarp_sirc_multi_nic_config_t)"
    comptime assert (
        size_of[HealthStats]() == HEALTH_STATS_SIZE_BYTES
    ), "HealthStats != sizeof(tuxwarp_health_stats_t)"
    comptime assert (
        size_of[AggregateStats]() == AGGREGATE_STATS_SIZE_BYTES
    ), "AggregateStats != sizeof(tuxwarp_multi_nic_aggregate_stats_t)"
    comptime assert (
        size_of[AdapterConfig]() == ADAPTER_CONFIG_SIZE_BYTES
    ), "AdapterConfig != sizeof(tuxwarp_transport_adapter_config_t)"
