# =============================================================================
# EtherCAT Wrapper — Capa FFI real sobre `libtuxwarp.so` (símbolos `ec_*`)
#
# Maestro EtherCAT autónomo sobre Ethernet crudo (AF_PACKET, EtherType 0x88A4)
# conforme a IEC 61158 / ETG.1000:
#   - enumeración de interfaces del sistema
#   - escaneo y configuración del bus (hasta 64 esclavas)
#   - acceso a registros ESC (APRD/APWR/FPRD/FPWR/BRD/BWR)
#   - máquina de estados AL (INIT/PreOP/SafeOP/OP) con ACK de errores
#   - relojes distribuidos (DC): SYNC0/SYNC1 y offset de reloj
#   - ciclo de datos de proceso (PDO) por direccionamiento lógico (LRW/LRD/LWR)
#   - buzón CoE (SDO upload/download)
#   - diagnóstico: contador de trabajo, tramas enviadas/perdidas
#
# Diseño:
#   * Sin asignación dinámica: los espejos de structs C los reserva el llamador
#     en la pila y se pasan por `MutPointer`; la ruta caliente no reserva.
#   * Los espejos respetan el layout ABI exacto (ver `comptime assert` en
#     `_assert_abi_layouts`).
#   * El puntero opaco `ec_master_t*` se guarda como `UInt64` y se reconstruye
#     como `MutPointer` solo en la frontera FFI.
#
# Sintaxis verificada contra Mojo 1.2.0: `def`/`var`/`comptime`, `EnumLike`,
# `external_call["simbolo", RetType](args)`, `Optional[Pointer]` para NULL,
# `NoneType` para `void`.
# =============================================================================

from std.ffi import CStringSpan, c_char, external_call
from std.memory import MutPointer, Pointer
from std.origin import ImmOrigin, ImmutAnyOrigin, MutAnyOrigin, MutOrigin
from std.sys import size_of

from framework_types import FrameworkStatus

# =============================================================================
# Constantes del protocolo (espejo de ethercat.h)
# =============================================================================

comptime EC_ETHERTYPE = UInt16(0x88A4)
comptime EC_MAX_SLAVES = 64
comptime EC_MAX_FRAME = 1518
comptime EC_MAX_DATAGRAM_DATA = 1024
comptime EC_MAX_SM = 8
comptime EC_MAX_FMMU = 4
comptime EC_MAX_MAILBOX = 256
comptime EC_MAX_INTERFACES = 16

comptime EC_BROADCAST_ADDR = UInt16(0x0000)
comptime EC_NODE_OFFSET = UInt16(0x1000)

# Registros ESC de uso habitual.
comptime EC_REG_TYPE = UInt16(0x0000)
comptime EC_REG_REVISION = UInt16(0x0008)
comptime EC_REG_STATION_ADDR = UInt16(0x0010)
comptime EC_REG_STATION_ALIAS = UInt16(0x0012)
comptime EC_REG_DL_STATUS = UInt16(0x0110)
comptime EC_REG_AL_CONTROL = UInt16(0x0120)
comptime EC_REG_AL_STATUS = UInt16(0x0130)
comptime EC_REG_AL_STATUS_CODE = UInt16(0x0134)
comptime EC_REG_RX_ERROR = UInt16(0x0300)
comptime EC_REG_CRC_ERROR = UInt16(0x0308)
comptime EC_REG_WD_COUNTER = UInt16(0x0442)
comptime EC_REG_DC_SYSTEM_TIME = UInt16(0x0910)
comptime EC_REG_DC_SYNC_ACT = UInt16(0x0981)
comptime EC_REG_DC_START0 = UInt16(0x0990)
comptime EC_REG_DC_CYCLE0 = UInt16(0x09A0)

# Estados de la máquina AL (`ec_state_t`). Se manejan como bytes porque el ABI
# los pasa como `uint8_t`; ACK/ERROR es la bandera 0x10 OR-eada al estado.
comptime EC_STATE_NONE = UInt8(0x00)
comptime EC_STATE_INIT = UInt8(0x01)
comptime EC_STATE_PREOP = UInt8(0x02)
comptime EC_STATE_BOOT = UInt8(0x03)
comptime EC_STATE_SAFEOP = UInt8(0x04)
comptime EC_STATE_OP = UInt8(0x08)
comptime EC_STATE_ACK = UInt8(0x10)

# Protocolos de buzón (mailbox).
comptime EC_MBX_AOE = UInt16(0x0001)
comptime EC_MBX_EOE = UInt16(0x0002)
comptime EC_MBX_COE = UInt16(0x0004)
comptime EC_MBX_FOE = UInt16(0x0008)
comptime EC_MBX_SOE = UInt16(0x0010)
comptime EC_MBX_VOE = UInt16(0x0020)

# =============================================================================
# Enumeración de comandos de datagrama (`ec_cmd_t`, contiguos 0..14)
# =============================================================================

@fieldwise_init
struct EcCmd(EnumLike, TrivialRegisterPassable):
    var value: Int32

    comptime NOP = Self(0)
    comptime APRD = Self(1)   # auto-increment read  (posición)
    comptime APWR = Self(2)   # auto-increment write (posición)
    comptime APRW = Self(3)   # auto-increment read/write
    comptime FPRD = Self(4)   # configured address read
    comptime FPWR = Self(5)   # configured address write
    comptime FPRW = Self(6)   # configured address read/write
    comptime BRD = Self(7)    # broadcast read
    comptime BWR = Self(8)    # broadcast write
    comptime BRW = Self(9)    # broadcast read/write
    comptime LRD = Self(10)   # logical read
    comptime LWR = Self(11)   # logical write
    comptime LRW = Self(12)   # logical read/write (PDO)
    comptime ARMW = Self(13)  # auto-inc read, multiple write (DC)
    comptime FRMW = Self(14)  # configured read, multiple write (DC)

    comptime _enum_is_exhaustive = False
    comptime _enum_case_names = ParameterList.of[
        "NOP".value,
        "APRD".value,
        "APWR".value,
        "APRW".value,
        "FPRD".value,
        "FPWR".value,
        "FPRW".value,
        "BRD".value,
        "BWR".value,
        "BRW".value,
        "LRD".value,
        "LWR".value,
        "LRW".value,
        "ARMW".value,
        "FRMW".value,
    ].values
    comptime _enum_case_types = TypeList.splat[15, NoneType].values

    # Los valores son contiguos desde 0: el discriminante es el propio valor.
    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)

    def _unsafe_get_enum_payload[
        id: Int
    ](ref self) -> ref[self] TypeList[
        Trait=AnyType, Self._enum_case_types
    ]()[id]:
        comptime assert False, "EcCmd no tiene payload"

    def name(self) -> String:
        match self:
            case .NOP:
                return "NOP"
            case .APRD:
                return "APRD"
            case .APWR:
                return "APWR"
            case .APRW:
                return "APRW"
            case .FPRD:
                return "FPRD"
            case .FPWR:
                return "FPWR"
            case .FPRW:
                return "FPRW"
            case .BRD:
                return "BRD"
            case .BWR:
                return "BWR"
            case .BRW:
                return "BRW"
            case .LRD:
                return "LRD"
            case .LWR:
                return "LWR"
            case .LRW:
                return "LRW"
            case .ARMW:
                return "ARMW"
            case .FRMW:
                return "FRMW"
            case _:
                return "UNKNOWN"

    # Comando como byte on-wire (campo `command` del datagrama).
    def byte(self) -> UInt8:
        return UInt8(self.value)

# =============================================================================
# Handle opaco del maestro (`ec_master_t*`)
# =============================================================================

# Envuelve el puntero opaco `ec_master_t*` como dirección cruda. Los campos de
# struct no pueden exponer `AnyOrigin`, por eso se guarda como `UInt64` y el
# `MutPointer` se reconstruye solo al llamar.
struct EcMaster(Movable):
    var raw: UInt64

    def __init__(out self):
        self.raw = 0

    def __init__(out self, raw: UInt64):
        self.raw = raw

    def is_valid(self) -> Bool:
        return self.raw != 0

    def _opaque(self) -> MutPointer[NoneType, MutAnyOrigin]:
        return MutPointer[NoneType, MutAnyOrigin](unsafe_from_address=Int(self.raw))

# Construye un `EcMaster` a partir de la dirección devuelta por C.
def _master_from_ptr(ptr: MutPointer[NoneType, MutAnyOrigin]) -> EcMaster:
    return EcMaster(UInt64(Int(ptr)))

# Convierte un `const char*` de C en `String` de Mojo.
def _cstring(ptr: Pointer[c_char, ImmutAnyOrigin]) -> String:
    return String(unsafe_from_utf8=CStringSpan(unsafe_from_ptr=ptr).as_bytes())

# =============================================================================
# Espejos ABI de structs C (reservados por el llamador en la pila)
# =============================================================================

# espejo de `ec_interface_t` (48 bytes = 32 + 6 + 2 pad + 4 + 1 + 3 pad).
@fieldwise_init
struct EcInterface(Copyable, Movable):
    var name: Array[UInt8, 32]
    var mac: Array[UInt8, 6]
    var _pad0: Array[UInt8, 2]
    var ifindex: Int32
    var is_up: Bool
    var _pad1: Array[UInt8, 3]

    def __init__(out self):
        self.name = Array[UInt8, 32](fill=UInt8(0))
        self.mac = Array[UInt8, 6](fill=UInt8(0))
        self._pad0 = Array[UInt8, 2](fill=UInt8(0))
        self.ifindex = 0
        self.is_up = False
        self._pad1 = Array[UInt8, 3](fill=UInt8(0))

# espejo de `ec_datagram_t` (40 bytes). El puntero `data` se guarda como
# dirección cruda (los campos de struct no pueden exponer `AnyOrigin`).
@fieldwise_init
struct EcDatagram(Copyable, Movable):
    var cmd: UInt8
    var idx: UInt8
    var adp: UInt16
    var ado: UInt16
    var address: UInt32
    var data_len: UInt16
    var irq: UInt16
    var working_counter: UInt16
    var _pad0: Array[UInt8, 6]
    var data: UInt64
    var more: Bool
    var _pad1: Array[UInt8, 3]
    var next_offset: UInt32

    def __init__(out self):
        self.cmd = 0
        self.idx = 0
        self.adp = 0
        self.ado = 0
        self.address = 0
        self.data_len = 0
        self.irq = 0
        self.working_counter = 0
        self._pad0 = Array[UInt8, 6](fill=UInt8(0))
        self.data = 0
        self.more = False
        self._pad1 = Array[UInt8, 3](fill=UInt8(0))
        self.next_offset = 0

# espejo de `ec_slave_t` (72 bytes).
@fieldwise_init
struct EcSlave(Copyable, Movable):
    var position: UInt16
    var station_addr: UInt16
    var alias: UInt16
    var config_addr: UInt16
    var vendor_id: UInt32
    var product_code: UInt32
    var revision: UInt32
    var serial: UInt32
    var al_state: UInt8
    var _pad0: Array[UInt8, 1]
    var al_status_code: UInt16
    var dl_status: UInt16
    var ports: UInt8
    var has_dc: Bool
    var is_lost: Bool
    var _pad1: Array[UInt8, 1]
    var mbx_proto: UInt16
    var i_bytes: UInt32
    var o_bytes: UInt32
    var i_offset: UInt32
    var o_offset: UInt32
    var _pad2: Array[UInt8, 4]
    var dc_offset: Int64
    var dc_delay: Int32
    var _pad3: Array[UInt8, 4]

    def __init__(out self):
        self.position = 0
        self.station_addr = 0
        self.alias = 0
        self.config_addr = 0
        self.vendor_id = 0
        self.product_code = 0
        self.revision = 0
        self.serial = 0
        self.al_state = 0
        self._pad0 = Array[UInt8, 1](fill=UInt8(0))
        self.al_status_code = 0
        self.dl_status = 0
        self.ports = 0
        self.has_dc = False
        self.is_lost = False
        self._pad1 = Array[UInt8, 1](fill=UInt8(0))
        self.mbx_proto = 0
        self.i_bytes = 0
        self.o_bytes = 0
        self.i_offset = 0
        self.o_offset = 0
        self._pad2 = Array[UInt8, 4](fill=UInt8(0))
        self.dc_offset = 0
        self.dc_delay = 0
        self._pad3 = Array[UInt8, 4](fill=UInt8(0))

# =============================================================================
# Enumeración de interfaces del sistema
# =============================================================================

# Número de interfaces de red enumerables (`EC_MAX_INTERFACES` como tope).
def interface_count() -> UInt32:
    return external_call["ec_interface_count", UInt32]()

# Interfaz en `index` (None si el índice está fuera de rango).
def interface(index: UInt32) -> Optional[Pointer[EcInterface, ImmutAnyOrigin]]:
    return external_call[
        "ec_interface", Optional[Pointer[EcInterface, ImmutAnyOrigin]]
    ](index)

# Índice de la interfaz `name` (coincidencia por prefijo exacto) o -1.
def interface_index(name: String) -> Int32:
    var c_name = name
    return external_call["ec_interface_index", Int32](c_name.as_c_string_span())

# Nombre de la interfaz en `index` (None si el índice está fuera de rango).
# `name[32]` es el primer campo de `ec_interface_t` (offset 0).
def interface_name(index: UInt32) -> Optional[String]:
    var ptr = interface(index)
    if not ptr:
        return None
    var name_ptr = Pointer[c_char, ImmutAnyOrigin](
        unsafe_from_address=Int(ptr.value())
    )
    return _cstring(name_ptr)

# =============================================================================
# Helpers puros de trama (testeables sin hardware)
# =============================================================================

# Serializa UN datagrama (cabecera 10 B + datos + WC 2 B). Devuelve los bytes
# escritos o 0 si el búfer es insuficiente.
def datagram_build[
    d_origin: ImmOrigin, o_origin: MutOrigin
](
    out_ptr: MutPointer[UInt8, o_origin],
    out_size: UInt32,
    cmd: UInt8,
    idx: UInt8,
    address: UInt32,
    data: Pointer[UInt8, d_origin],
    length: UInt16,
    more: Bool,
) -> UInt32:
    return external_call["ec_datagram_build", UInt32](
        out_ptr, out_size, cmd, idx, address, data, length, more
    )

# Deserializa el datagrama que comienza en `in_ptr`. Devuelve los bytes
# consumidos (para avanzar al siguiente) o 0 si el búfer es insuficiente.
def datagram_parse[
    i_origin: ImmOrigin, o_origin: MutOrigin
](
    in_ptr: Pointer[UInt8, i_origin],
    in_len: UInt32,
    out_ptr: MutPointer[EcDatagram, o_origin],
) -> UInt32:
    return external_call["ec_datagram_parse", UInt32](in_ptr, in_len, out_ptr)

# Escribe la cabecera EtherCAT de 2 B y devuelve su valor de 16 bits.
def frame_header[
    o_origin: MutOrigin
](out_ptr: MutPointer[UInt8, o_origin], datagram_bytes: UInt16) -> UInt16:
    return external_call["ec_frame_header", UInt16](out_ptr, datagram_bytes)

# =============================================================================
# Ciclo de vida del maestro
# =============================================================================

# Crea un contexto de maestro (no abre la interfaz todavía).
def master_create() -> EcMaster:
    return _master_from_ptr(
        external_call["ec_master_create", MutPointer[NoneType, MutAnyOrigin]]()
    )

# Abre `ifname` como maestro EtherCAT (AF_PACKET, EtherType 0x88A4).
def master_open(handle: EcMaster, ifname: String) -> FrameworkStatus:
    var c_ifname = ifname
    return FrameworkStatus(
        external_call["ec_master_open", Int32](
            handle._opaque(), c_ifname.as_c_string_span()
        )
    )

# Abre el maestro con redundancia de red (NIC primaria + secundaria).
def master_open_redundant(
    handle: EcMaster, ifname: String, redundant_ifname: String
) -> FrameworkStatus:
    var c_ifname = ifname
    var c_redundant = redundant_ifname
    return FrameworkStatus(
        external_call["ec_master_open_redundant", Int32](
            handle._opaque(),
            c_ifname.as_c_string_span(),
            c_redundant.as_c_string_span(),
        )
    )

# Cierra la interfaz (idempotente).
def master_close(handle: EcMaster):
    external_call["ec_master_close", NoneType](handle._opaque())

# Destruye el contexto del maestro (libera todos los recursos).
def master_destroy(handle: EcMaster):
    external_call["ec_master_destroy", NoneType](handle._opaque())

# True si la interfaz está abierta.
def master_is_open(handle: EcMaster) -> Bool:
    return external_call["ec_master_is_open", Bool](handle._opaque())

# Nombre de la interfaz asociada (cadena vacía si el C devuelve NULL).
def master_interface(handle: EcMaster) -> String:
    var ptr = external_call[
        "ec_master_interface", Optional[Pointer[c_char, ImmutAnyOrigin]]
    ](handle._opaque())
    if not ptr:
        return String()
    return _cstring(ptr.value())

# Ajusta el timeout por defecto de las operaciones (µs).
def master_set_timeout(handle: EcMaster, timeout_us: UInt32):
    external_call["ec_master_set_timeout", NoneType](
        handle._opaque(), timeout_us
    )

# =============================================================================
# Escaneo y configuración del bus
# =============================================================================

# Enumera las esclavas presentes. Devuelve el nº de esclavas o -1 en error.
def master_scan(handle: EcMaster) -> Int32:
    return external_call["ec_master_scan", Int32](handle._opaque())

# Configura las esclavas (dirección de estación, SII/EEPROM y buzón).
# Devuelve 0 en éxito o -1 en error.
def master_config_init(handle: EcMaster) -> Int32:
    return external_call["ec_master_config_init", Int32](handle._opaque())

# Configura el mapa de proceso (SM/FMMU y direcciones lógicas del IOMap).
# Devuelve 0 en éxito o -1 en error.
def master_config_map(handle: EcMaster) -> Int32:
    return external_call["ec_master_config_map", Int32](handle._opaque())

# Número de esclavas detectadas.
def master_slave_count(handle: EcMaster) -> UInt32:
    return external_call["ec_master_slave_count", UInt32](handle._opaque())

# Esclava en `index` (None si el índice está fuera de rango).
def master_slave(
    handle: EcMaster, index: UInt32
) -> Optional[Pointer[EcSlave, ImmutAnyOrigin]]:
    return external_call[
        "ec_master_slave", Optional[Pointer[EcSlave, ImmutAnyOrigin]]
    ](handle._opaque(), index)

# Puntero al mapa de proceso (IOMap); None si no está configurado.
def master_iomap(handle: EcMaster) -> Optional[Pointer[UInt8, ImmutAnyOrigin]]:
    return external_call[
        "ec_master_iomap", Optional[Pointer[UInt8, ImmutAnyOrigin]]
    ](handle._opaque())

# Tamaño del mapa de proceso en bytes.
def master_iomap_size(handle: EcMaster) -> UInt32:
    return external_call["ec_master_iomap_size", UInt32](handle._opaque())

# =============================================================================
# Acceso a registros ESC
# =============================================================================

# `adp` = auto-incremento (posición) o dirección de estación; `ado` = offset.
def master_read_reg[
    o_origin: MutOrigin
](
    handle: EcMaster,
    adp: UInt16,
    ado: UInt16,
    out_ptr: MutPointer[UInt8, o_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_read_reg", Int32](
        handle._opaque(), adp, ado, out_ptr, length
    )

def master_write_reg[
    i_origin: ImmOrigin
](
    handle: EcMaster,
    adp: UInt16,
    ado: UInt16,
    in_ptr: Pointer[UInt8, i_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_write_reg", Int32](
        handle._opaque(), adp, ado, in_ptr, length
    )

# Direccionamiento por dirección de estación configurada (FPRD/FPWR).
def master_fp_read[
    o_origin: MutOrigin
](
    handle: EcMaster,
    adp: UInt16,
    ado: UInt16,
    out_ptr: MutPointer[UInt8, o_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_fp_read", Int32](
        handle._opaque(), adp, ado, out_ptr, length
    )

def master_fp_write[
    i_origin: ImmOrigin
](
    handle: EcMaster,
    adp: UInt16,
    ado: UInt16,
    in_ptr: Pointer[UInt8, i_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_fp_write", Int32](
        handle._opaque(), adp, ado, in_ptr, length
    )

def master_broadcast_read[
    o_origin: MutOrigin
](
    handle: EcMaster,
    ado: UInt16,
    out_ptr: MutPointer[UInt8, o_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_broadcast_read", Int32](
        handle._opaque(), ado, out_ptr, length
    )

def master_broadcast_write[
    i_origin: ImmOrigin
](
    handle: EcMaster,
    ado: UInt16,
    in_ptr: Pointer[UInt8, i_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_broadcast_write", Int32](
        handle._opaque(), ado, in_ptr, length
    )

# Direccionamiento lógico (datos de proceso).
def master_lrw[
    b_origin: MutOrigin
](
    handle: EcMaster,
    logical_addr: UInt32,
    buf: MutPointer[UInt8, b_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_lrw", Int32](
        handle._opaque(), logical_addr, buf, length
    )

def master_lrd[
    o_origin: MutOrigin
](
    handle: EcMaster,
    logical_addr: UInt32,
    out_ptr: MutPointer[UInt8, o_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_lrd", Int32](
        handle._opaque(), logical_addr, out_ptr, length
    )

def master_lwr[
    i_origin: ImmOrigin
](
    handle: EcMaster,
    logical_addr: UInt32,
    in_ptr: Pointer[UInt8, i_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_lwr", Int32](
        handle._opaque(), logical_addr, in_ptr, length
    )

# Lectura + escritura múltiple (relojes distribuidos).
def master_armw[
    b_origin: MutOrigin
](
    handle: EcMaster,
    adp: UInt16,
    ado: UInt16,
    buf: MutPointer[UInt8, b_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_armw", Int32](
        handle._opaque(), adp, ado, buf, length
    )

def master_frmw[
    b_origin: MutOrigin
](
    handle: EcMaster,
    adp: UInt16,
    ado: UInt16,
    buf: MutPointer[UInt8, b_origin],
    length: UInt16,
) -> Int32:
    return external_call["ec_master_frmw", Int32](
        handle._opaque(), adp, ado, buf, length
    )

# =============================================================================
# Máquina de estados AL
# =============================================================================

# Lee el estado AL (`state`) y el código de estado (`status_code`) de `adp`.
def master_read_state[
    s_origin: MutOrigin, c_origin: MutOrigin
](
    handle: EcMaster,
    adp: UInt16,
    state: MutPointer[UInt8, s_origin],
    status_code: MutPointer[UInt16, c_origin],
) -> Int32:
    return external_call["ec_master_read_state", Int32](
        handle._opaque(), adp, state, status_code
    )

# Solicita un estado y espera a alcanzarlo (con ACK de errores).
def master_request_state(
    handle: EcMaster, adp: UInt16, state: UInt8, timeout_us: UInt32
) -> Int32:
    return external_call["ec_master_request_state", Int32](
        handle._opaque(), adp, state, timeout_us
    )

# Comprueba que la esclava `adp` está en `req_state` (con timeout).
def master_statecheck(
    handle: EcMaster, adp: UInt16, req_state: UInt8, timeout_us: UInt32
) -> Int32:
    return external_call["ec_master_statecheck", Int32](
        handle._opaque(), adp, req_state, timeout_us
    )

# Escribe el registro de control AL con ACK de error.
def master_write_state(
    handle: EcMaster, adp: UInt16, state: UInt8
) -> Int32:
    return external_call["ec_master_write_state", Int32](
        handle._opaque(), adp, state
    )

# Lleva TODAS las esclavas a `state` (BWR) y espera (degradación elegante).
def master_request_all_states(
    handle: EcMaster, state: UInt8, timeout_us: UInt32
) -> Int32:
    return external_call["ec_master_request_all_states", Int32](
        handle._opaque(), state, timeout_us
    )

# =============================================================================
# Relojes distribuidos (DC)
# =============================================================================

# Mide retardos de propagación y compensa el offset de reloj del bus.
def master_config_dc(handle: EcMaster) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["ec_master_config_dc", Int32](handle._opaque())
    )

# Activa/desactiva SYNC0 en la esclava `index` (1..N).
def master_sync0(
    handle: EcMaster,
    index: UInt32,
    act: Bool,
    cycle_ns: UInt32,
    shift_ns: Int32,
) -> Int32:
    return external_call["ec_master_sync0", Int32](
        handle._opaque(), index, act, cycle_ns, shift_ns
    )

# Activa/desactiva SYNC0 y SYNC1 en la esclava `index`.
def master_sync01(
    handle: EcMaster,
    index: UInt32,
    act: Bool,
    cycle0_ns: UInt32,
    shift0_ns: Int32,
    cycle1_ns: UInt32,
    shift1_ns: Int32,
) -> Int32:
    return external_call["ec_master_sync01", Int32](
        handle._opaque(),
        index,
        act,
        cycle0_ns,
        shift0_ns,
        cycle1_ns,
        shift1_ns,
    )

# Último tiempo de sistema DC leído del bus (ns, epoch 2000-01-01).
def master_dc_time(handle: EcMaster) -> Int64:
    return external_call["ec_master_dc_time", Int64](handle._opaque())

# =============================================================================
# Ciclo de datos de proceso (PDO)
# =============================================================================

# Envía una trama de proceso (LRW) con las salidas del IOMap.
def master_send_processdata(handle: EcMaster) -> Int32:
    return external_call["ec_master_send_processdata", Int32](handle._opaque())

# Recibe la trama de proceso y valida el contador de trabajo esperado.
def master_receive_processdata(
    handle: EcMaster, timeout_us: UInt32
) -> Int32:
    return external_call["ec_master_receive_processdata", Int32](
        handle._opaque(), timeout_us
    )

# =============================================================================
# Buzón / CoE (SDO)
# =============================================================================

# Lee un objeto CoE (SDO upload). `size` entra con el tamaño del búfer y sale
# con el leído.
def master_sdo_read[
    o_origin: MutOrigin, s_origin: MutOrigin
](
    handle: EcMaster,
    slave_index: UInt32,
    index: UInt16,
    subindex: UInt8,
    out_ptr: MutPointer[UInt8, o_origin],
    size: MutPointer[UInt32, s_origin],
    timeout_us: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["ec_master_sdo_read", Int32](
            handle._opaque(),
            slave_index,
            index,
            subindex,
            out_ptr,
            size,
            timeout_us,
        )
    )

# Escribe un objeto CoE (SDO download).
def master_sdo_write[
    i_origin: ImmOrigin
](
    handle: EcMaster,
    slave_index: UInt32,
    index: UInt16,
    subindex: UInt8,
    in_ptr: Pointer[UInt8, i_origin],
    size: UInt32,
    timeout_us: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["ec_master_sdo_write", Int32](
            handle._opaque(),
            slave_index,
            index,
            subindex,
            in_ptr,
            size,
            timeout_us,
        )
    )

# =============================================================================
# Diagnóstico
# =============================================================================

def master_working_counter(handle: EcMaster) -> UInt16:
    return external_call["ec_master_working_counter", UInt16](handle._opaque())

def master_expected_wkc(handle: EcMaster) -> UInt16:
    return external_call["ec_master_expected_wkc", UInt16](handle._opaque())

def master_frames_sent(handle: EcMaster) -> UInt64:
    return external_call["ec_master_frames_sent", UInt64](handle._opaque())

def master_frames_lost(handle: EcMaster) -> UInt64:
    return external_call["ec_master_frames_lost", UInt64](handle._opaque())

# Envío/recepción de datagramas EtherCAT crudos (protocolo avanzado).
def master_send[
    i_origin: ImmOrigin
](
    handle: EcMaster, datagrams: Pointer[UInt8, i_origin], length: UInt32
) -> Int32:
    return external_call["ec_master_send", Int32](
        handle._opaque(), datagrams, length
    )

def master_recv[
    o_origin: MutOrigin
](
    handle: EcMaster,
    buffer: MutPointer[UInt8, o_origin],
    bufsize: UInt32,
    timeout_us: UInt32,
) -> Int32:
    return external_call["ec_master_recv", Int32](
        handle._opaque(), buffer, bufsize, timeout_us
    )

# =============================================================================
# Utilidades de estado AL
# =============================================================================

# Nombre legible de un byte de estado AL (considera la bandera ACK/ERROR).
def state_name(state: UInt8) -> String:
    var base = state & UInt8(0x0F)
    var name: String
    if base == EC_STATE_INIT:
        name = "INIT"
    elif base == EC_STATE_PREOP:
        name = "PREOP"
    elif base == EC_STATE_BOOT:
        name = "BOOT"
    elif base == EC_STATE_SAFEOP:
        name = "SAFEOP"
    elif base == EC_STATE_OP:
        name = "OP"
    elif base == EC_STATE_NONE:
        name = "NONE"
    else:
        name = "UNKNOWN"
    if state & EC_STATE_ACK != 0 and base != EC_STATE_NONE:
        name += "+ACK"
    return name

# =============================================================================
# Sonda de layout ABI (verificada en tiempo de compilación)
# =============================================================================

# Comprueba que los espejos Mojo coinciden con `sizeof` de los structs C.
def _assert_abi_layouts():
    comptime assert (
        size_of[EcInterface]() == 48
    ), "EcInterface != sizeof(ec_interface_t)"
    comptime assert (
        size_of[EcDatagram]() == 40
    ), "EcDatagram != sizeof(ec_datagram_t)"
    comptime assert size_of[EcSlave]() == 72, "EcSlave != sizeof(ec_slave_t)"
