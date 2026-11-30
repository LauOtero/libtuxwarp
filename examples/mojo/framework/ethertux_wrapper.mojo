# =============================================================================
# EtherTux Wrapper — Capa FFI real sobre `libtuxwarp.so` (símbolos `et_*`)
#
# EtherTux es el tejido de comunicación determinista para Ethernet comercial
# (EtherType 0x88B5): 6 clases de servicio (P0–P5), FEC Reed-Solomon, QoS con
# token bucket jerárquico + LAPM, planificador TDMA (superframe), ET-Sync,
# registro de topología, ET-MBX y ADN local determinista (AALID).
#
# Diseño:
#   * Sin asignación dinámica: los espejos de structs C se reservan en la PILA
#     con `stack_allocation` (setup, nunca en la ruta caliente).
#   * Los espejos respetan el layout ABI exacto (ver `comptime assert`).
#   * Los punteros opacos (`et_master_t*`, `et_qos_t*`, ...) se guardan como
#     `UInt64` y se reconstruyen como `MutPointer` solo en la frontera FFI.
#
# Sintaxis verificada contra Mojo 1.2.0: `def`/`var`/`comptime`, `EnumLike`,
# `external_call["simbolo", RetType](args)`, `stack_allocation[count, T,
# alignment=N]()`.
# =============================================================================

from std.ffi import CStringSpan, c_char, external_call
from std.memory import MutPointer, Pointer, stack_allocation
from std.origin import ImmutAnyOrigin, MutAnyOrigin, MutOrigin
from std.sys import size_of

from framework_types import FrameworkStatus

# =============================================================================
# Constantes del protocolo (espejo de ethertux.h)
# =============================================================================

comptime ET_ETHERTYPE = UInt16(0x88B5)
comptime ET_HEADER_SIZE = 26          # cabecera EtherTux en el cable
comptime ET_ETH_HDR_SIZE = 14         # cabecera Ethernet II
comptime ET_MAX_FRAME = 1518          # MTU Ethernet estándar
comptime ET_MAX_PAYLOAD = 1478        # MAX_FRAME - ETH_HDR - HEADER
comptime ET_MAX_NODES = 64
comptime ET_MAX_FLOWS = 255
comptime ET_PRIORITIES = 6
comptime ET_P0_MAX_FRAME = 64         # las P0 se limitan a 64 B

comptime ET_SLOT_FREE = UInt16(0xFFFF)
comptime ET_LOCAL_ID_MAX = UInt16(0xFFFF)
comptime ET_LOCAL_ID_NONE = UInt16(0xFFFF)

comptime ET_MBX_CHANNELS = 8
comptime ET_MBX_SEGMENT_BYTES = 512
comptime ET_MBX_MAX_RETRIES = 3
comptime ET_MBX_ACK_SIZE = 4
comptime ET_DISCOVERY_REPLY_SIZE = 8

comptime ET_OP_SLAVE = UInt8(0)
comptime ET_OP_MASTER = UInt8(1)

# Bits de `Flags` (§4.2).
comptime ET_FLAG_FEC = UInt8(0x01)
comptime ET_FLAG_PREEMPTABLE = UInt8(0x02)
comptime ET_FLAG_EXPRESS = UInt8(0x04)
comptime ET_FLAG_DISCOVERY = UInt8(0x08)
comptime ET_FLAG_FRM = UInt8(0x10)

# =============================================================================
# Enumeraciones (EnumLike; C `enum` -> `Int32` en la ABI)
# =============================================================================

# Tipos de trama (campo `Type`, §4.3). Valores 1..12 (no contiguos desde 0).
@fieldwise_init
struct EtType(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime DATA = Self(0x01)
    comptime FEC = Self(0x02)
    comptime CONTROL = Self(0x03)
    comptime SYNC = Self(0x04)
    comptime LAPM = Self(0x05)
    comptime DISCOVERY = Self(0x06)
    comptime SYNC_CALIBRATED = Self(0x07)
    comptime STATE_CHANGE = Self(0x08)
    comptime MAILBOX_DATA = Self(0x09)
    comptime MAILBOX_ACK = Self(0x0A)
    comptime SYNC_REPORT = Self(0x0B)
    comptime TOPO_CHECK = Self(0x0C)

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "DATA".value,
        "FEC".value,
        "CONTROL".value,
        "SYNC".value,
        "LAPM".value,
        "DISCOVERY".value,
        "SYNC_CALIBRATED".value,
        "STATE_CHANGE".value,
        "MAILBOX_DATA".value,
        "MAILBOX_ACK".value,
        "SYNC_REPORT".value,
        "TOPO_CHECK".value,
    ].values
    comptime _enum_case_types = TypeList.splat[12, NoneType].values

    # El discriminante es el índice del caso: los valores parten de 1.
    def _get_enum_discriminant(self) -> Int:
        return Int(self.value) - 1

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EtType no tiene payload"

    def name(self) -> String:
        match self:
            case .DATA:
                return "DATA"
            case .FEC:
                return "FEC"
            case .CONTROL:
                return "CONTROL"
            case .SYNC:
                return "SYNC"
            case .LAPM:
                return "LAPM"
            case .DISCOVERY:
                return "DISCOVERY"
            case .SYNC_CALIBRATED:
                return "SYNC_CALIBRATED"
            case .STATE_CHANGE:
                return "STATE_CHANGE"
            case .MAILBOX_DATA:
                return "MAILBOX_DATA"
            case .MAILBOX_ACK:
                return "MAILBOX_ACK"
            case .SYNC_REPORT:
                return "SYNC_REPORT"
            case .TOPO_CHECK:
                return "TOPO_CHECK"
            case _:
                return "UNKNOWN"

# Clase de servicio / prioridad (P0 = máxima, P5 = mínima).
@fieldwise_init
struct EtPriority(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime P0 = Self(0)
    comptime P1 = Self(1)
    comptime P2 = Self(2)
    comptime P3 = Self(3)
    comptime P4 = Self(4)
    comptime P5 = Self(5)

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "P0".value,
        "P1".value,
        "P2".value,
        "P3".value,
        "P4".value,
        "P5".value,
    ].values
    comptime _enum_case_types = TypeList.splat[6, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EtPriority no tiene payload"

# Estado ET-ESM del nodo emisor (§6.1).
@fieldwise_init
struct EtState(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime INIT = Self(0)
    comptime CONFIG = Self(1)
    comptime SAFE = Self(2)
    comptime OP = Self(3)
    comptime FAULT = Self(4)

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "INIT".value,
        "CONFIG".value,
        "SAFE".value,
        "OP".value,
        "FAULT".value,
    ].values
    comptime _enum_case_types = TypeList.splat[5, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EtState no tiene payload"

    def name(self) -> String:
        match self:
            case .INIT:
                return "INIT"
            case .CONFIG:
                return "CONFIG"
            case .SAFE:
                return "SAFE"
            case .OP:
                return "OP"
            case .FAULT:
                return "FAULT"
            case _:
                return "UNKNOWN"

# Modo FEC Reed-Solomon.
@fieldwise_init
struct EtFecMode(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime OFF = Self(0)
    comptime LIGHT = Self(1)      # RS(10,8): 25 % de overhead
    comptime ROBUST = Self(2)     # RS(16,8): 100 % de overhead

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "OFF".value,
        "LIGHT".value,
        "ROBUST".value,
    ].values
    comptime _enum_case_types = TypeList.splat[3, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EtFecMode no tiene payload"

# Estado de sincronización del nodo.
@fieldwise_init
struct EtSyncStatus(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime OK = Self(0)
    comptime WARN = Self(1)
    comptime OUT_OF_SYNC = Self(2)

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "OK".value,
        "WARN".value,
        "OUT_OF_SYNC".value,
    ].values
    comptime _enum_case_types = TypeList.splat[3, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EtSyncStatus no tiene payload"

    def name(self) -> String:
        match self:
            case .OK:
                return "OK"
            case .WARN:
                return "WARN"
            case .OUT_OF_SYNC:
                return "OUT_OF_SYNC"
            case _:
                return "UNKNOWN"

# Modo de transmisión (llamada al sistema vs. anillo en user space).
@fieldwise_init
struct EtTxMode(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime AUTO = Self(0)
    comptime SYSCALL = Self(1)
    comptime RING = Self(2)

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "AUTO".value,
        "SYSCALL".value,
        "RING".value,
    ].values
    comptime _enum_case_types = TypeList.splat[3, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EtTxMode no tiene payload"

# Resultado de una solicitud de admisión AALID.
@fieldwise_init
struct EtAalidResult(EnumLike, Trivialfalse

    comptime OK = Self(0)
    comptime COLLISION = Self(1)
    comptime DUPLICATE = Self(2)
    comptime CLONE = Self(3)
    comptime FULL = Self(4)
    comptime INVALID = Self(5)

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "OK".value,
        "COLLISION".value,
        "DUPLICATE".value,
        "CLONE".value,
        "FULL".value,
        "INVALID".value,
    ].values
    comptime _enum_case_types = TypeList.splat[6, NoneType].values

    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EtAalidResult no tiene payload"

# =============================================================================
# Handle opaco genérico para los punteros `et_*_t*` de la biblioteca
# =============================================================================

# Envuelve un puntero opaco C (`et_master_t*`, `et_qos_t*`, `et_fec_t*`, ...) como
# dirección cruda. Los campos de struct no pueden exponer `AnyOrigin`, por eso
# se guarda como `UInt64` y se reconstruye el `MutPointer` solo al llamar.
struct EtHandle(Movable):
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

# Construye un `EtHandle` a partir de la dirección devuelta por C.
def _handle_from_ptr(ptr: MutPointer[NoneType, MutAnyOrigin]) -> EtHandle:
    return EtHandle(UInt64(Int(ptr)))

# Convierte un `const char*` de C en `String` de Mojo.
def _cstring(ptr: Pointer[c_char, ImmutAnyOrigin]) -> String:
    return String(unsafe_from_utf8=CStringSpan(unsafe_from_ptr=ptr).as_bytes())

# =============================================================================
# Espejos ABI de structs C (reservados en la pila por el llamador)
# =============================================================================

# espejo de `et_header_t` (48 bytes).
@fieldwise_init
struct EtHeader(Copyable, Movable):
    var type: UInt8
    var priority: UInt8
    var flags: UInt8
    var state: UInt8
    var flow_id: UInt8
    var _pad0: Array[UInt8, 3]
    var seq_num: UInt32
    var _pad1: Array[UInt8, 4]
    var tx_timestamp: UInt64
    var rx_timestamp: UInt64
    var wkc: UInt16
    var block_id: UInt16
    var flow_count: UInt8
    var _pad2: Array[UInt8, 3]
    var crc32: UInt32

    def __init__(out self):
        self.type = 0
        self.priority = 0
        self.flags = 0
        self.state = 0
        self.flow_id = 0
        self._pad0 = Array[UInt8, 3](fill=UInt8(0))
        self.seq_num = 0
        self._pad1 = Array[UInt8, 4](fill=UInt8(0))
        self.tx_timestamp = 0
        self.rx_timestamp = 0
        self.wkc = 0
        self.block_id = 0
        self.flow_count = 0
        self._pad2 = Array[UInt8, 3](fill=UInt8(0))
        self.crc32 = 0

# espejo de `et_bucket_cfg_t` (16 bytes).
@fieldwise_init
struct EtBucketCfg(Copyable, Movable):
    var rate_bytes_per_sec: UInt64
    var burst_bytes: UInt32
    var _pad: UInt32

    def __init__(out self):
        self.rate_bytes_per_sec = 0
        self.burst_bytes = 0
        self._pad = 0

# espejo de `et_qos_config_t` (104 bytes).
@fieldwise_init
struct EtQosConfig(Copyable, Movable):
    var bucket: Array[EtBucketCfg, ET_PRIORITIES]
    var pause_percent: UInt8
    var lapm_enabled: Bool
    var lapm_high_percent: UInt8
    var lapm_low_percent: UInt8
    var _pad: Array[UInt8, 4]

    def __init__(out self):
        self.bucket = Array[EtBucketCfg, ET_PRIORITIES](
            fill=EtBucketCfg()
        )
        self.pause_percent = 0
        self.lapm_enabled = False
        self.lapm_high_percent = 0
        self.lapm_low_percent = 0
        self._pad = Array[UInt8, 4](fill=UInt8(0))

# espejo de `et_qos_stats_t` (40 bytes).
@fieldwise_init
struct EtQosStats(Copyable, Movable):
    var admitted: UInt64
    var backpressure: UInt64
    var dropped: UInt64
    var degraded: UInt64
    var bytes_admitted: UInt64

    def __init__(out self):
        self.admitted = 0
        self.backpressure = 0
        self.dropped = 0
        self.degraded = 0
        self.bytes_admitted = 0

# espejo de `et_sync_config_t` (12 bytes).
@fieldwise_init
struct EtSyncConfig(Copyable, Movable):
    var warn_threshold_ns: UInt32
    var out_of_sync_threshold_ns: UInt32
    var report_period_frames: UInt32

    def __init__(out self):
        self.warn_threshold_ns = 0
        self.out_of_sync_threshold_ns = 0
        self.report_period_frames = 0

# espejo de `et_sync_stats_t` (24 bytes).
@fieldwise_init
struct EtSyncStats(Copyable, Movable):
    var nodes: UInt32
    var ok: UInt32
    var warn: UInt32
    var out_of_sync: UInt32
    var max_abs_offset_ns: UInt64

    def __init__(out self):
        self.nodes = 0
        self.ok = 0
        self.warn = 0
        self.out_of_sync = 0
        self.max_abs_offset_ns = 0

# espejo de `et_master_stats_t` (104 bytes = 13 × uint64).
@fieldwise_init
struct EtMasterStats(Copyable, Movable):
    var frames_tx: UInt64
    var frames_rx: UInt64
    var bytes_tx: UInt64
    var bytes_rx: UInt64
    var dropped: UInt64
    var backpressure: UInt64
    var fec_blocks: UInt64
    var frame_errors: UInt64
    var duplicates_tx: UInt64
    var wkc_mismatches: UInt64
    var sync_out_of_sync: UInt64
    var mbx_retries: UInt64
    var local_id_dropped: UInt64

    def __init__(out self):
        self.frames_tx = 0
        self.frames_rx = 0
        self.bytes_tx = 0
        self.bytes_rx = 0
        self.dropped = 0
        self.backpressure = 0
        self.fec_blocks = 0
        self.frame_errors = 0
        self.duplicates_tx = 0
        self.wkc_mismatches = 0
        self.sync_out_of_sync = 0
        self.mbx_retries = 0
        self.local_id_dropped = 0

# espejo de `et_slave_stats_t` (48 bytes = 6 × uint64).
@fieldwise_init
struct EtSlaveStats(Copyable, Movable):
    var frames_tx: UInt64
    var frames_rx: UInt64
    var bytes_tx: UInt64
    var bytes_rx: UInt64
    var dropped: UInt64
    var frame_errors: UInt64

    def __init__(out self):
        self.frames_tx = 0
        self.frames_rx = 0
        self.bytes_tx = 0
        self.bytes_rx = 0
        self.dropped = 0
        self.frame_errors = 0

# espejo de `et_aalid_config_t` (12 bytes).
@fieldwise_init
struct EtAalidConfig(Copyable, Movable):
    var id_max: UInt16
    var _pad: UInt16
    var grace_ms: UInt32
    var table_slots: UInt32

    def __init__(out self):
        self.id_max = 0
        self._pad = 0
        self.grace_ms = 0
        self.table_slots = 0

# espejo de `et_aalid_stats_t` (56 bytes).
@fieldwise_init
struct EtAalidStats(Copyable, Movable):
    var admissions: UInt64
    var collisions: UInt64
    var duplicates: UInt64
    var released: UInt64
    var expired: UInt64
    var clone_mac: UInt64
    var occupied: UInt32
    var _pad: UInt32

    def __init__(out self):
        self.admissions = 0
        self.collisions = 0
        self.duplicates = 0
        self.released = 0
        self.expired = 0
        self.clone_mac = 0
        self.occupied = 0
        self._pad = 0

# espejo de `et_node_t` (40 bytes = 8 + 8 + 8 + 4 + 4 + 1 + 7 pad).
# Estado de un nodo observado por el maestro (identidad, sincronía, vida).
@fieldwise_init
struct EtNode(Copyable, Movable):
    var id: UInt16
    var mac: Array[UInt8, 6]
    var last_seen_ns: Int64
    var clock_offset_ns: Int64
    var rtt_ns: UInt32
    var missed_cycles: UInt32
    var lost: Bool
    var _pad: Array[UInt8, 7]

    def __init__(out self):
        self.id = 0
        self.mac = Array[UInt8, 6](fill=UInt8(0))
        self.last_seen_ns = 0
        self.clock_offset_ns = 0
        self.rtt_ns = 0
        self.missed_cycles = 0
        self.lost = False
        self._pad = Array[UInt8, 7](fill=UInt8(0))

# espejo de `et_topology_config_t` (12 bytes = 1 + 3 pad + 4 + 4).
@fieldwise_init
struct EtTopologyConfig(Copyable, Movable):
    var wkc_mismatch_threshold: UInt8
    var _pad: Array[UInt8, 3]
    var hot_connect_period_frames: UInt32
    var heartbeat_timeout_frames: UInt32

    def __init__(out self):
        self.wkc_mismatch_threshold = 0
        self._pad = Array[UInt8, 3](fill=UInt8(0))
        self.hot_connect_period_frames = 0
        self.heartbeat_timeout_frames = 0

# =============================================================================
# Helpers puros (sin hardware): se pueden verificar de forma determinista
# =============================================================================

# Nombre legible del tipo de trama (llama a `et_type_name`).
def type_name[frame_type: Int32]() -> String:
    var ptr = external_call["et_type_name", Pointer[c_char, ImmutAnyOrigin]](
        frame_type
    )
    return _cstring(ptr)

# Bytes en el cable de una trama: 14 + 26 + payload + 4 + 20.
def wire_frame_bytes(payload_len: UInt32) -> UInt32:
    return external_call["et_wire_frame_bytes", UInt32](payload_len)

# Tramas por segundo que permite el enlace (techo físico del enlace).
def wire_pps(link_bps: UInt64, payload_len: UInt32) -> UInt32:
    return external_call["et_wire_pps", UInt32](link_bps, payload_len)

# Carga útil máxima que cabe a `pps` tramas/s en un enlace de `link_bps`.
def payload_for_pps(link_bps: UInt64, pps: UInt32) -> UInt32:
    return external_call["et_payload_for_pps", UInt32](link_bps, pps)

# Tiempo de transmisión de una trama a la tasa del enlace.
def tx_time_ns(frame_bytes: UInt32, link_bps: UInt64) -> UInt64:
    return external_call["et_tx_time_ns", UInt64](frame_bytes, link_bps)

# Velocidad del enlace en bps según sysfs (0 si no se puede leer).
def link_speed_bps(ifname: String) -> UInt64:
    var c_ifname = ifname
    return external_call["et_link_speed_bps", UInt64](
        c_ifname.as_c_string_span()
    )

# =============================================================================
# Maestro EtherTux
# =============================================================================

# Crea un contexto de maestro (no abre la interfaz todavía).
def master_create() -> EtHandle:
    return _handle_from_ptr(
        external_call["et_master_create", MutPointer[NoneType, MutAnyOrigin]]()
    )

# Abre `ifname` como EtherTux (AF_PACKET, 0x88B5). 1 Gbps / 1 ms por defecto.
def master_open(handle: EtHandle, ifname: String) -> FrameworkStatus:
    var c_ifname = ifname
    return FrameworkStatus(
        external_call["et_master_open", Int32](
            handle._opaque(), c_ifname.as_c_string_span()
        )
    )

# Abre declarando la tasa del enlace y el periodo del superframe.
def master_open_ex(
    handle: EtHandle, ifname: String, link_bps: UInt64, cycle_ns: UInt32
) -> FrameworkStatus:
    var c_ifname = ifname
    return FrameworkStatus(
        external_call["et_master_open_ex", Int32](
            handle._opaque(), c_ifname.as_c_string_span(), link_bps, cycle_ns
        )
    )

# Abre detectando la velocidad real del enlace (1G/2.5G/5G/10G).
def master_open_auto(handle: EtHandle, ifname: String) -> FrameworkStatus:
    var c_ifname = ifname
    return FrameworkStatus(
        external_call["et_master_open_auto", Int32](
            handle._opaque(), c_ifname.as_c_string_span()
        )
    )

# Cierra la interfaz (idempotente).
def master_close(handle: EtHandle):
    external_call["et_master_close", NoneType](handle._opaque())

# Destruye el contexto del maestro (libera todos los recursos).
def master_destroy(handle: EtHandle):
    external_call["et_master_destroy", NoneType](handle._opaque())

# True si la interfaz está abierta.
def master_is_open(handle: EtHandle) -> Bool:
    return external_call["et_master_is_open", Bool](handle._opaque())

# Nombre de la interfaz asociada (o cadena vacía si no hay).
# El C devuelve NULL si el maestro no está abierto: se modela como `Optional`.
def master_interface(handle: EtHandle) -> String:
    var ptr = external_call[
        "et_master_interface", Optional[Pointer[c_char, ImmutAnyOrigin]]
    ](handle._opaque())
    if not ptr:
        return String()
    return _cstring(ptr.value())

# Asocia (sin tomar propiedad) el planificador TDMA al maestro.
def master_attach_scheduler(master: EtHandle, sched: EtHandle) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_attach_scheduler", Int32](
            master._opaque(), sched._opaque()
        )
    )

# Asociaciones opcionales (sin propiedad) de los módulos v0.1.0.
def master_attach_topology(master: EtHandle, topo: EtHandle) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_attach_topology", Int32](
            master._opaque(), topo._opaque()
        )
    )

def master_attach_sync(master: EtHandle, sync: EtHandle) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_attach_sync", Int32](
            master._opaque(), sync._opaque()
        )
    )

def master_attach_esm(master: EtHandle, esm: EtHandle) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_attach_esm", Int32](
            master._opaque(), esm._opaque()
        )
    )

def master_attach_mbx(master: EtHandle, mbx: EtHandle) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_attach_mbx", Int32](
            master._opaque(), mbx._opaque()
        )
    )

def master_attach_frm(master: EtHandle, frm: EtHandle) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_attach_frm", Int32](
            master._opaque(), frm._opaque()
        )
    )

# --- Envío ---

# Envía una PDU (aplica QoS, CRC-32C y, si procede, marca FEC).
def master_send[
    origin: MutOrigin
](
    handle: EtHandle,
    priority: EtPriority,
    frame_type: EtType,
    flow_id: UInt8,
    payload: MutPointer[UInt8, origin],
    length: UInt16,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_send", Int32](
            handle._opaque(),
            UInt8(priority.value),
            frame_type.value,
            flow_id,
            payload,
            length,
        )
    )

# Envía a un nodo concreto usando su ID local (destino unicast).
def master_send_to[
    origin: MutOrigin
](
    handle: EtHandle,
    dest_id: UInt16,
    priority: EtPriority,
    frame_type: EtType,
    flow_id: UInt8,
    payload: MutPointer[UInt8, origin],
    length: UInt16,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_send_to", Int32](
            handle._opaque(),
            dest_id,
            UInt8(priority.value),
            frame_type.value,
            flow_id,
            payload,
            length,
        )
    )

# Envía sin copiar la carga útil (cabecera + payload en dos iovecs).
def master_send_zerocopy[
    origin: MutOrigin
](
    handle: EtHandle,
    priority: EtPriority,
    frame_type: EtType,
    flow_id: UInt8,
    payload: MutPointer[UInt8, origin],
    length: UInt16,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_send_zerocopy", Int32](
            handle._opaque(),
            UInt8(priority.value),
            frame_type.value,
            flow_id,
            payload,
            length,
        )
    )

# Envía con pacing por hardware (SO_TXTIME) si la NIC lo soporta.
def master_send_at[
    origin: MutOrigin
](
    handle: EtHandle,
    priority: EtPriority,
    frame_type: EtType,
    flow_id: UInt8,
    payload: MutPointer[UInt8, origin],
    length: UInt16,
    tx_deadline_ns: UInt64,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_send_at", Int32](
            handle._opaque(),
            UInt8(priority.value),
            frame_type.value,
            flow_id,
            payload,
            length,
            tx_deadline_ns,
        )
    )

# --- Recepción ---

# Recibe una PDU. Devuelve los bytes de carga útil (o -1 en timeout/error).
# `hdr` y `payload` son ranuras de salida reservadas por el llamador.
def master_recv[
    h_origin: MutOrigin, p_origin: MutOrigin
](
    handle: EtHandle,
    header: MutPointer[EtHeader, h_origin],
    payload: MutPointer[UInt8, p_origin],
    bufsize: UInt32,
    timeout_us: UInt32,
) -> Int32:
    return external_call["et_master_recv", Int32](
        handle._opaque(), header, payload, bufsize, timeout_us
    )

# --- Heartbeat / nodos ---

# Marca caídos los nodos sin heartbeat en 3 superframes. Devuelve cuántos.
def master_heartbeat(handle: EtHandle, now_ns: UInt64) -> UInt32:
    return external_call["et_master_heartbeat", UInt32](
        handle._opaque(), now_ns
    )

# Número de nodos conocidos por el maestro.
def master_node_count(handle: EtHandle) -> UInt32:
    return external_call["et_master_node_count", UInt32](handle._opaque())

# Lee el nodo en `index`. Devuelve True si se rellenó `out_ptr`.
def master_node[
    o_origin: MutOrigin
](
    handle: EtHandle, index: UInt32, out_ptr: MutPointer[EtNode, o_origin]
) -> Bool:
    return external_call["et_master_node", Bool](
        handle._opaque(), index, out_ptr
    )

# Sincroniza el reloj de un nodo por RTT (offset ≈ -RTT/2).
def master_rtt_sync(
    handle: EtHandle, mac: Pointer[UInt8, ImmutAnyOrigin], rtt_ns: UInt32
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_rtt_sync", Int32](
            handle._opaque(), mac, rtt_ns
        )
    )

# ET-WKC de la última trama recibida.
def master_last_wkc(handle: EtHandle) -> UInt16:
    return external_call["et_master_last_wkc", UInt16](handle._opaque())

# --- ID local determinista (AALID) en el maestro ---

# Activa el esquema de ID local (Nivel 2) en el maestro.
def master_enable_local_ids[
    c_origin: MutOrigin
](
    handle: EtHandle, cfg: MutPointer[EtAalidConfig, c_origin]
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_enable_local_ids", Int32](
            handle._opaque(), cfg
        )
    )

# Fija el ID local del maestro y deriva de él su MAC de origen (LAA).
def master_set_local_id(handle: EtHandle, local_id: UInt16) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_set_local_id", Int32](
            handle._opaque(), local_id
        )
    )

# ID local del maestro (`ET_LOCAL_ID_NONE` si no hay).
def master_local_id(handle: EtHandle) -> UInt16:
    return external_call["et_master_local_id", UInt16](handle._opaque())

# Autoridad de admisión: resuelve el ID final de una MAC (Nivel 2).
def master_admit_node[
    m_origin: ImmOrigin, i_origin: MutOrigin, r_origin: MutOrigin
](
    handle: EtHandle,
    mac: Pointer[UInt8, m_origin],
    nonce: UInt32,
    now_ms: UInt64,
    out_id: MutPointer[UInt16, i_origin],
    out_result: MutPointer[EtAalidResult, r_origin],
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_admit_node", Int32](
            handle._opaque(), mac, nonce, now_ms, out_id, out_result
        )
    )

# Libera los IDs sin heartbeat dentro del tiempo de gracia. Devuelve cuántos.
def master_expire_local_ids(handle: EtHandle, now_ms: UInt64) -> UInt32:
    return external_call["et_master_expire_local_ids", UInt32](
        handle._opaque(), now_ms
    )

# True si una trama dirigida a `mac` interesa a este maestro.
def master_accepts_destination[
    m_origin: ImmOrigin
](
    handle: EtHandle, mac: Pointer[UInt8, m_origin]
) -> Bool:
    return external_call["et_master_accepts_destination", Bool](
        handle._opaque(), mac
    )

# --- Estadísticas y modo TX ---

def master_stats[
    o_origin: MutOrigin
](
    handle: EtHandle, out_ptr: MutPointer[EtMasterStats, o_origin]
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_stats", Int32](handle._opaque(), out_ptr)
    )

def master_reset_stats(handle: EtHandle):
    external_call["et_master_reset_stats", NoneType](handle._opaque())

# Selecciona el camino de transmisión (syscall vs. anillo TX).
def master_set_tx_mode(handle: EtHandle, mode: EtTxMode) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_set_tx_mode", Int32](
            handle._opaque(), mode.value
        )
    )

# True si el anillo de transmisión está activo en esta interfaz.
def master_tx_ring_active(handle: EtHandle) -> Bool:
    return external_call["et_master_tx_ring_active", Bool](handle._opaque())

# Fija la política QoS del maestro.
def master_set_qos[
    c_origin: MutOrigin
](
    handle: EtHandle, cfg: MutPointer[EtQosConfig, c_origin]
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_set_qos", Int32](handle._opaque(), cfg)
    )

# Fija el modo FEC del maestro.
def master_set_fec(handle: EtHandle, mode: EtFecMode) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_master_set_fec", Int32](handle._opaque(), mode.value)
    )

# =============================================================================
# QoS: token bucket jerárquico + backpressure + LAPM
# =============================================================================

def qos_create() -> EtHandle:
    return _handle_from_ptr(
        external_call["et_qos_create", MutPointer[NoneType, MutAnyOrigin]]()
    )

def qos_destroy(qos: EtHandle):
    external_call["et_qos_destroy", NoneType](qos._opaque())

# Rellena `cfg` con la configuración por defecto.
def qos_default_config[
    c_origin: MutOrigin
](cfg: MutPointer[EtQosConfig, c_origin]):
    external_call["et_qos_default_config", NoneType](cfg)

# Aplica una configuración a un planificador QoS.
def qos_configure[
    c_origin: MutOrigin
](qos: EtHandle, cfg: MutPointer[EtQosConfig, c_origin]) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_qos_configure", Int32](qos._opaque(), cfg)
    )

# Control de admisión: devuelve SUCCESS / ERROR_BACKPRESSURE / ERROR_DROPPED.
def qos_admit(
    qos: EtHandle, priority: UInt8, num_bytes: UInt32, now_ns: UInt64
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_qos_admit", Int32](
            qos._opaque(), priority, num_bytes, now_ns
        )
    )

# True si el productor de esa clase debe pausarse (backpressure activa).
def qos_backpressure(qos: EtHandle, priority: UInt8) -> Bool:
    return external_call["et_qos_backpressure", Bool](
        qos._opaque(), priority
    )

# Prioridad efectiva tras aplicar LAPM (puede ser mayor que la nominal).
def qos_effective_priority(qos: EtHandle, priority: UInt8) -> UInt8:
    return external_call["et_qos_effective_priority", UInt8](
        qos._opaque(), priority
    )

def qos_stats[
    o_origin: MutOrigin
](qos: EtHandle, out_ptr: MutPointer[EtQosStats, o_origin]) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_qos_stats", Int32](qos._opaque(), out_ptr)
    )

def qos_reset_stats(qos: EtHandle):
    external_call["et_qos_reset_stats", NoneType](qos._opaque())

# =============================================================================
# FEC Reed-Solomon bloque a bloque
# =============================================================================

# Crea un codec RS(n,k) explícito (1 <= k < n <= 64). Devuelve NULL si inválido.
def fec_create(k: UInt8, n: UInt8) -> EtHandle:
    return _handle_from_ptr(
        external_call["et_fec_create", MutPointer[NoneType, MutAnyOrigin]](k, n)
    )

# Crea el codec asociado a un modo predefinido (OFF => handle inválido/NULL).
def fec_create_mode(mode: EtFecMode) -> EtHandle:
    return _handle_from_ptr(
        external_call["et_fec_create_mode", MutPointer[NoneType, MutAnyOrigin]](
            mode.value
        )
    )

def fec_destroy(fec: EtHandle):
    external_call["et_fec_destroy", NoneType](fec._opaque())

def fec_k(fec: EtHandle) -> UInt8:
    return external_call["et_fec_k", UInt8](fec._opaque())

def fec_n(fec: EtHandle) -> UInt8:
    return external_call["et_fec_n", UInt8](fec._opaque())

def fec_overhead_percent(fec: EtHandle) -> UInt32:
    return external_call["et_fec_overhead_percent", UInt32](fec._opaque())

# Codifica `k` bloques de datos en `n-k` bloques de paridad. `data` y `parity`
# son arrays de punteros (`uint8_t* const*`) reservados por el llamador.
def fec_encode(
    fec: EtHandle,
    data: MutPointer[MutPointer[UInt8, MutAnyOrigin], MutAnyOrigin],
    parity: MutPointer[MutPointer[UInt8, MutAnyOrigin], MutAnyOrigin],
    length: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_fec_encode", Int32](
            fec._opaque(), data, parity, length
        )
    )

# Reconstruye in situ hasta `n-k` bloques perdidos.
def fec_decode(
    fec: EtHandle,
    blocks: MutPointer[MutPointer[UInt8, MutAnyOrigin], MutAnyOrigin],
    present: Pointer[Bool, ImmutAnyOrigin],
    length: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_fec_decode", Int32](
            fec._opaque(), blocks, present, length
        )
    )

# =============================================================================
# Planificador TDMA (superframe con ventanas dedicadas)
# =============================================================================

# `cycle_ns` = 0 usa 1 ms; `link_bps` = 0 usa 1 Gbps.
def sched_create(cycle_ns: UInt32, link_bps: UInt64) -> EtHandle:
    return _handle_from_ptr(
        external_call["et_sched_create", MutPointer[NoneType, MutAnyOrigin]](
            cycle_ns, link_bps
        )
    )

def sched_destroy(sched: EtHandle):
    external_call["et_sched_destroy", NoneType](sched._opaque())

# Reparte el superframe en las cuatro ventanas (control, det., rate, BE).
def sched_set_windows(
    sched: EtHandle,
    control_ns: UInt32,
    deterministic_ns: UInt32,
    rate_ns: UInt32,
    best_effort_ns: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_sched_set_windows", Int32](
            sched._opaque(), control_ns, deterministic_ns, rate_ns, best_effort_ns
        )
    )

def sched_add_slot(
    sched: EtHandle,
    priority: UInt8,
    node: UInt16,
    frame_bytes: UInt16,
    offset_ns: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_sched_add_slot", Int32](
            sched._opaque(), priority, node, frame_bytes, offset_ns
        )
    )

def sched_remove_node(sched: EtHandle, node: UInt16) -> Int32:
    return external_call["et_sched_remove_node", Int32](sched._opaque(), node)

def sched_slot_count(sched: EtHandle) -> UInt32:
    return external_call["et_sched_slot_count", UInt32](sched._opaque())

def sched_cycle_ns(sched: EtHandle) -> UInt32:
    return external_call["et_sched_cycle_ns", UInt32](sched._opaque())

# Ventana activa en `now_ns` (0=control, 1=det., 2=rate, 3=BE).
def sched_window_at(sched: EtHandle, now_ns: UInt64) -> UInt8:
    return external_call["et_sched_window_at", UInt8](sched._opaque(), now_ns)

# True si esa prioridad puede transmitir en la ventana actual.
def sched_can_transmit(
    sched: EtHandle, priority: UInt8, now_ns: UInt64
) -> Bool:
    return external_call["et_sched_can_transmit", Bool](
        sched._opaque(), priority, now_ns
    )

# =============================================================================
# ET-ESM: máquina de estados del nodo (§6.1)
# =============================================================================

def esm_create() -> EtHandle:
    return _handle_from_ptr(
        external_call["et_esm_create", MutPointer[NoneType, MutAnyOrigin]]()
    )

def esm_destroy(esm: EtHandle):
    external_call["et_esm_destroy", NoneType](esm._opaque())

def esm_reset(esm: EtHandle):
    external_call["et_esm_reset", NoneType](esm._opaque())

def esm_state(esm: EtHandle) -> EtState:
    return EtState(external_call["et_esm_state", Int32](esm._opaque()))

# Transiciones válidas: INIT→CONFIG→SAFE→OP y cualquiera→FAULT; FAULT→INIT.
def esm_can_transition[from_state: Int32, to_state: Int32]() -> Bool:
    return external_call["et_esm_can_transition", Bool](from_state, to_state)

# Aplica una transición validada.
def esm_request(esm: EtHandle, next_state: EtState) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_esm_request", Int32](esm._opaque(), next_state.value)
    )

# Tráfico permitido en cada estado (§6.1).
def esm_allows_traffic[
    type_value: Int32, priority: Int32
](state: EtState) -> Bool:
    return external_call["et_esm_allows_traffic", Bool](
        state.value, type_value, priority
    )

# =============================================================================
# ET-Sync + Monitor de ventana de sincronización (§5)
# =============================================================================

def sync_create() -> EtHandle:
    return _handle_from_ptr(
        external_call["et_sync_create", MutPointer[NoneType, MutAnyOrigin]]()
    )

def sync_destroy(sync: EtHandle):
    external_call["et_sync_destroy", NoneType](sync._opaque())

def sync_default_config[
    c_origin: MutOrigin
](cfg: MutPointer[EtSyncConfig, c_origin]):
    external_call["et_sync_default_config", NoneType](cfg)

def sync_configure[
    c_origin: MutOrigin
](sync: EtHandle, cfg: MutPointer[EtSyncConfig, c_origin]) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_sync_configure", Int32](sync._opaque(), cfg)
    )

# Modelo de retardo calibrado del switch para un nodo.
def sync_set_link_delay(
    sync: EtHandle, node_id: UInt16, delay_ns: UInt32
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_sync_set_link_delay", Int32](
            sync._opaque(), node_id, delay_ns
        )
    )

# Deriva estimada en partes por billón (Δoffset/Δt).
def sync_drift_ppb[
    o_origin: MutOrigin
](sync: EtHandle, node_id: UInt16, out_ppb: MutPointer[Int64, o_origin]) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_sync_drift_ppb", Int32](
            sync._opaque(), node_id, out_ppb
        )
    )

def sync_stats[
    o_origin: MutOrigin
](sync: EtHandle, out_ptr: MutPointer[EtSyncStats, o_origin]) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_sync_stats", Int32](sync._opaque(), out_ptr)
    )

# Carga útil de `SyncCalibrated`: timestamp de referencia del maestro (8 B).
def sync_build_calibrated[
    o_origin: MutOrigin
](master_ns: UInt64, out_ptr: MutPointer[UInt8, o_origin]) -> UInt32:
    return external_call["et_sync_build_calibrated", UInt32](master_ns, out_ptr)

# Parseo de `SyncCalibrated`.
def sync_parse_calibrated[
    i_origin: ImmOrigin, o_origin: MutOrigin
](
    data: Pointer[UInt8, i_origin],
    length: UInt32,
    out_master_ns: MutPointer[UInt64, o_origin],
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_sync_parse_calibrated", Int32](
            data, length, out_master_ns
        )
    )

# =============================================================================
# Topología (§6.2–6.5)
# =============================================================================

def topology_create() -> EtHandle:
    return _handle_from_ptr(
        external_call["et_topology_create", MutPointer[NoneType, MutAnyOrigin]]()
    )

def topology_destroy(topo: EtHandle):
    external_call["et_topology_destroy", NoneType](topo._opaque())

def topology_configure[
    c_origin: MutOrigin
](topo: EtHandle, cfg: MutPointer[EtTopologyConfig, c_origin]) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_topology_configure", Int32](topo._opaque(), cfg)
    )

def topology_remove(topo: EtHandle, node_id: UInt16) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_topology_remove", Int32](topo._opaque(), node_id)
    )

def topology_count(topo: EtHandle) -> UInt32:
    return external_call["et_topology_count", UInt32](topo._opaque())

def topology_next_free_slot(topo: EtHandle) -> UInt16:
    return external_call["et_topology_next_free_slot", UInt16](topo._opaque())

def topology_assign_slot(
    topo: EtHandle, node_id: UInt16, slot: UInt16
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_topology_assign_slot", Int32](
            topo._opaque(), node_id, slot
        )
    )

# True si algún nodo superó el umbral de discrepancias y toca `TopoCheck`.
def topology_needs_topo_check[
    o_origin: MutOrigin
](topo: EtHandle, out_node_id: MutPointer[UInt16, o_origin]) -> Bool:
    return external_call["et_topology_needs_topo_check", Bool](
        topo._opaque(), out_node_id
    )

# Marca en FAULT los nodos sin heartbeat y libera sus slots. Devuelve cuántos.
def topology_tick(
    topo: EtHandle, now_ns: UInt64, cycle_ns: UInt32
) -> UInt32:
    return external_call["et_topology_tick", UInt32](
        topo._opaque(), now_ns, cycle_ns
    )

# True si toca un `Discovery` unicast a una dirección libre (Hot Connect).
def topology_hot_connect_due[
    o_origin: MutOrigin
](
    topo: EtHandle, frame_index: UInt64, out_node_addr: MutPointer[UInt16, o_origin]
) -> Bool:
    return external_call["et_topology_hot_connect_due", Bool](
        topo._opaque(), frame_index, out_node_addr
    )

# =============================================================================
# ADN local determinista (AALID)
# =============================================================================

# MAC local (LAA) del ID: 02:00:00:00:ID[15:8]:ID[7:0].
def aalid_mac[
    o_origin: MutOrigin
](local_id: UInt16, out_ptr: MutPointer[UInt8, o_origin]) -> UInt32:
    return external_call["et_aalid_mac", UInt32](local_id, out_ptr)

# ID codificado en una MAC local (`ET_LOCAL_ID_NONE` si no lo es).
def aalid_id_from_mac[
    m_origin: ImmOrigin
](mac: Pointer[UInt8, m_origin]) -> UInt16:
    return external_call["et_aalid_id_from_mac", UInt16](mac)

# Nivel 1: ID candidato (CRC-32C de la MAC plegado a 16 bits).
def aalid_candidate[
    m_origin: ImmOrigin
](mac: Pointer[UInt8, m_origin]) -> UInt16:
    return external_call["et_aalid_candidate", UInt16](mac)

# Nivel 1 alternativo sin CRC: hash multiplicativo (fallback portable).
def aalid_candidate_mul[
    m_origin: ImmOrigin
](mac: Pointer[UInt8, m_origin]) -> UInt16:
    return external_call["et_aalid_candidate_mul", UInt16](mac)

# Backoff determinista derivado de la MAC: entero en [0, slots).
def aalid_backoff_slots[
    m_origin: ImmOrigin
](mac: Pointer[UInt8, m_origin], slots: UInt32) -> UInt32:
    return external_call["et_aalid_backoff_slots", UInt32](mac, slots)

def aalid_default_config[
    c_origin: MutOrigin
](cfg: MutPointer[EtAalidConfig, c_origin]):
    external_call["et_aalid_default_config", NoneType](cfg)

def aalid_create[
    c_origin: ImmOrigin
](cfg: Pointer[EtAalidConfig, c_origin]) -> EtHandle:
    return _handle_from_ptr(
        external_call["et_aalid_create", MutPointer[NoneType, MutAnyOrigin]](cfg)
    )

def aalid_destroy(aalid: EtHandle):
    external_call["et_aalid_destroy", NoneType](aalid._opaque())

# Resuelve el ID final de `mac` (Nivel 2). `out_id` y `out_result` son salidas.
def aalid_admit[
    m_origin: ImmOrigin, i_origin: MutOrigin, r_origin: MutOrigin
](
    aalid: EtHandle,
    mac: Pointer[UInt8, m_origin],
    nonce: UInt32,
    now_ms: UInt64,
    out_id: MutPointer[UInt16, i_origin],
    out_result: MutPointer[EtAalidResult, r_origin],
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_aalid_admit", Int32](
            aalid._opaque(), mac, nonce, now_ms, out_id, out_result
        )
    )

def aalid_release(aalid: EtHandle, local_id: UInt16) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_aalid_release", Int32](aalid._opaque(), local_id)
    )

def aalid_lookup[
    m_origin: ImmOrigin, o_origin: MutOrigin
](
    aalid: EtHandle,
    mac: Pointer[UInt8, m_origin],
    out_id: MutPointer[UInt16, o_origin],
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_aalid_lookup", Int32](aalid._opaque(), mac, out_id)
    )

# Refresca el temporizador de vida de un ID (mantiene viva la entrada CAM).
def aalid_heartbeat(
    aalid: EtHandle, local_id: UInt16, now_ms: UInt64
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_aalid_heartbeat", Int32](
            aalid._opaque(), local_id, now_ms
        )
    )

# Libera los IDs sin heartbeat dentro del tiempo de gracia. Devuelve cuántos.
def aalid_expire(aalid: EtHandle, now_ms: UInt64) -> UInt32:
    return external_call["et_aalid_expire", UInt32](aalid._opaque(), now_ms)

def aalid_stats[
    o_origin: MutOrigin
](aalid: EtHandle, out_ptr: MutPointer[EtAalidStats, o_origin]) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_aalid_stats", Int32](aalid._opaque(), out_ptr)
    )

def aalid_is_occupied(aalid: EtHandle, local_id: UInt16) -> Bool:
    return external_call["et_aalid_is_occupied", Bool](
        aalid._opaque(), local_id
    )

# =============================================================================
# Esclavo EtherTux
# =============================================================================

# Crea un contexto de esclavo. `link_bps`/`cycle_ns` a 0 usan 1 Gbps / 1 ms.
def slave_create(ifname: String, link_bps: UInt64, cycle_ns: UInt32) -> EtHandle:
    var c_ifname = ifname
    return _handle_from_ptr(
        external_call["et_slave_create", MutPointer[NoneType, MutAnyOrigin]](
            c_ifname.as_c_string_span(), link_bps, cycle_ns
        )
    )

def slave_destroy(slave: EtHandle):
    external_call["et_slave_destroy", NoneType](slave._opaque())

def slave_open(slave: EtHandle, ifname: String) -> FrameworkStatus:
    var c_ifname = ifname
    return FrameworkStatus(
        external_call["et_slave_open", Int32](
            slave._opaque(), c_ifname.as_c_string_span()
        )
    )

def slave_close(slave: EtHandle):
    external_call["et_slave_close", NoneType](slave._opaque())

# Modo actual (SLAVE).
def slave_mode(slave: EtHandle) -> UInt8:
    return external_call["et_slave_mode", UInt8](slave._opaque())

def slave_stats[
    o_origin: MutOrigin
](slave: EtHandle, out_ptr: MutPointer[EtSlaveStats, o_origin]) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_slave_stats", Int32](slave._opaque(), out_ptr)
    )

# Envía una trama EtherTux sin destino específico (difusión).
def slave_send[
    origin: MutOrigin
](
    slave: EtHandle,
    priority: EtPriority,
    frame_type: EtType,
    flow_id: UInt8,
    payload: MutPointer[UInt8, origin],
    length: UInt16,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["et_slave_send", Int32](
            slave._opaque(),
            UInt8(priority.value),
            frame_type.value,
            flow_id,
            payload,
            length,
        )
    )

# Recibe una trama EtherTux. Devuelve los bytes de carga útil (-1 en timeout).
def slave_recv[
    h_origin: MutOrigin, p_origin: MutOrigin
](
    slave: EtHandle,
    header: MutPointer[EtHeader, h_origin],
    payload: MutPointer[UInt8, p_origin],
    bufsize: UInt32,
    timeout_us: UInt32,
) -> Int32:
    return external_call["et_slave_recv", Int32](
        slave._opaque(), header, payload, bufsize, timeout_us
    )

# =============================================================================
# Sonda de layout ABI (verificada en tiempo de compilación)
# =============================================================================

# Comprueba que todos los espejos Mojo coinciden con `sizeof` de los structs C.
def _assert_abi_layouts():
    comptime assert size_of[EtHeader]() == 48, "EtHeader != sizeof(et_header_t)"
    comptime assert (
        size_of[EtQosConfig]() == 104
    ), "EtQosConfig != sizeof(et_qos_config_t)"
    comptime assert (
        size_of[EtQosStats]() == 40
    ), "EtQosStats != sizeof(et_qos_stats_t)"
    comptime assert (
        size_of[EtSyncConfig]() == 12
    ), "EtSyncConfig != sizeof(et_sync_config_t)"
    comptime assert (
        size_of[EtSyncStats]() == 24
    ), "EtSyncStats != sizeof(et_sync_stats_t)"
    comptime assert (
        size_of[EtMasterStats]() == 104
    ), "EtMasterStats != sizeof(et_master_stats_t)"
    comptime assert (
        size_of[EtSlaveStats]() == 48
    ), "EtSlaveStats != sizeof(et_slave_stats_t)"
    comptime assert (
        size_of[EtAalidConfig]() == 12
    ), "EtAalidConfig != sizeof(et_aalid_config_t)"
    comptime assert (
        size_of[EtAalidStats]() == 56
    ), "EtAalidStats != sizeof(et_aalid_stats_t)"
    comptime assert size_of[EtBucketCfg]() == 16, "EtBucketCfg != sizeof(et_bucket_cfg_t)"
    comptime assert size_of[EtNode]() == 40, "EtNode != sizeof(et_node_t)"
    comptime assert (
        size_of[EtTopologyConfig]() == 12
    ), "EtTopologyConfig != sizeof(et_topology_config_t)"
