# =============================================================================
# Resilience Wrapper — Capa FFI real sobre `libtuxwarp.so`
#
# Resiliencia absoluta (F4) e integridad de datos (HWACCEL), contra los símbolos
# reales exportados:
#   - RS-1: snapshot A/B con *seqlock* (`snapshot_*`): lectura consistente
#           sin bloqueos, escritor por doble buffer.
#   - RS-3: Write-Ahead Log transaccional idempotente (`wal_*`), con CRC por
#           entrada y `fsync` por lotes.
#   - RS-6: *golden image* de escritura atómica vía `rename` (`golden_*`).
#   - CRC-32C Castagnoli (`crc32c*`), con selección de backend acelerado y
#     autodiagnóstico bit-exacto.
#   - Álgebra GF(2^8) (`gf8_*`) y FEC Reed-Solomon sistemático (`rs_*`).
#
# Diseño determinista:
#   * Sin asignación dinámica en la ruta caliente: los espejos de structs C los
#     reserva el llamador con `stack_allocation` (setup) y se pasan por
#     `MutPointer`. El CRC y el FEC no reservan nunca.
#   * Los espejos respetan el layout ABI exacto de C, con relleno explícito y
#     verificación `comptime assert` en `_assert_abi_layouts()`.
#   * Los parámetros declarados `const` en C se reciben igualmente como
#     `MutPointer` (Mojo no distingue constness en la frontera FFI); la
#     constness queda documentada en cada función.
#
# Sintaxis verificada contra Mojo 1.2.0.
# =============================================================================

from std.ffi import CStringSpan, c_char, external_call
from std.memory import MutPointer, Pointer, stack_allocation
from std.origin import ImmutAnyOrigin, MutAnyOrigin, MutOrigin
from std.sys import size_of

from framework_types import FrameworkStatus

# =============================================================================
# Constantes ABI (espejo de resilience.h / hwaccel.h)
# =============================================================================

# RS-3: longitud máxima de ruta del WAL y de un registro.
comptime WAL_PATH_MAX = 256
comptime WAL_REC_MAX = 1048576

# RS-1/RS-3: tamaños ABI sondeados con la .so real.
comptime SNAPSHOT_SIZE_BYTES = 32
comptime WAL_SIZE_BYTES = 280

# HWACCEL: cota del bloque RS(N,K), cota del sistema a invertir y tile SIMD.
comptime RS_MAX_N = 64
comptime RS_MAX_D = 32
comptime RS_TILE_BYTES = 256
comptime HWACCEL_ABI_VERSION = UInt32(1)

# =============================================================================
# Espejos ABI de structs C
# =============================================================================

# Espejo exacto de `snapshot_t` (32 bytes): el escritor publica el buffer
# activo mediante `seq`/`active` atómicos (seqlock). Los dos punteros `buf[2]`
# se modelan como direcciones crudas (los campos de struct no exponen orígenes).
@fieldwise_init
struct Snapshot(Copyable, Movable):
    # Tamaño del payload
    var size: UInt32
    # Seqlock del escritor (`_Atomic`)
    var seq: UInt32
    # Buffer publicado: 0 ó 1 (`_Atomic`)
    var active: UInt32
    # Relleno hasta `buf` (offset 16)
    var _pad0: Array[UInt8, 4]
    # Dirección de `buf[0]` (buffer A)
    var buf_a: UInt64
    # Dirección de `buf[1]` (buffer B)
    var buf_b: UInt64

    def __init__(out self):
        self.size = 0
        self.seq = 0
        self.active = 0
        self._pad0 = Array[UInt8, 4](fill=UInt8(0))
        self.buf_a = 0
        self.buf_b = 0

# Espejo exacto de `wal_t` (280 bytes): `fd`, ruta, lote y `seq` persistente.
@fieldwise_init
struct Wal(Copyable, Movable):
    # fd del fichero WAL (-1 si cerrado)
    var fd: Int32
    # Ruta del WAL (terminada en NUL)
    var path: Array[UInt8, WAL_PATH_MAX]
    # Entradas entre `fsync`
    var batch: UInt32
    # Entradas escritas desde el último `fsync`
    var pending: UInt32
    # Relleno hasta `seq` (offset 272)
    var _pad0: Array[UInt8, 4]
    # Número de secuencia monótono
    var seq: UInt64

    def __init__(out self):
        self.fd = -1
        self.path = Array[UInt8, WAL_PATH_MAX](fill=UInt8(0))
        self.batch = 0
        self.pending = 0
        self._pad0 = Array[UInt8, 4](fill=UInt8(0))
        self.seq = 0

# =============================================================================
# Utilidades internas
# =============================================================================

# Convierte un `const char*` de C en `String` de Mojo.
def _cstring(ptr: Pointer[c_char, ImmutAnyOrigin]) -> String:
    return String(unsafe_from_utf8=CStringSpan(unsafe_from_ptr=ptr).as_bytes())

# =============================================================================
# RS-1: snapshot A/B con seqlock (`snapshot_*`)
# =============================================================================

# Inicializa el snapshot con un payload de `size` bytes. C: `status_t snapshot_init(snapshot_t*, uint32_t)`.
# Reserva los dos buffers A/B; invocar en arranque, nunca en la ruta caliente.
def snapshot_init[origin: MutOrigin](
    s: MutPointer[Snapshot, origin], size: UInt32
) -> FrameworkStatus:
    return FrameworkStatus(external_call["snapshot_init", Int32](s, size))

# Publica `size` bytes del estado. C: `status_t snapshot_write(snapshot_t*, const void*, uint32_t)`.
def snapshot_write[origin: MutOrigin, d_origin: MutOrigin](
    s: MutPointer[Snapshot, origin],
    data: MutPointer[UInt8, d_origin],
    size: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(external_call["snapshot_write", Int32](s, data, size))

# Lee el snapshot de forma consistente (reintenta si hay carrera con el escritor).
# C: `status_t snapshot_read(const snapshot_t*, void*, uint32_t)`.
def snapshot_read[s_origin: MutOrigin, o_origin: MutOrigin](
    s: MutPointer[Snapshot, s_origin],
    out_data: MutPointer[UInt8, o_origin],
    size: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["snapshot_read", Int32](s, out_data, size)
    )

# Número de secuencia (par = estable, impar = escritura en curso).
# C: `uint32_t snapshot_sequence(const snapshot_t*)`.
def snapshot_sequence[origin: MutOrigin](s: MutPointer[Snapshot, origin]) -> UInt32:
    return external_call["snapshot_sequence", UInt32](s)

# Libera los buffers del snapshot. C: `void snapshot_destroy(snapshot_t*)`.
def snapshot_destroy[origin: MutOrigin](s: MutPointer[Snapshot, origin]):
    external_call["snapshot_destroy", NoneType](s)

# =============================================================================
# RS-3: Write-Ahead Log transaccional (`wal_*`)
# =============================================================================

# Abre (o crea) el WAL en `path` con `batch` entradas entre `fsync`.
# C: `status_t wal_open(wal_t*, const char*, uint32_t)`.
def wal_open[origin: MutOrigin](
    w: MutPointer[Wal, origin], path: String, batch: UInt32
) -> FrameworkStatus:
    var c_path = path
    return FrameworkStatus(
        external_call["wal_open", Int32](w, c_path.as_c_string_span(), batch)
    )

# Añade un registro de `length` bytes. C: `status_t wal_append(wal_t*, const void*, uint32_t)`.
def wal_append[origin: MutOrigin, r_origin: MutOrigin](
    w: MutPointer[Wal, origin],
    rec: MutPointer[UInt8, r_origin],
    length: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(external_call["wal_append", Int32](w, rec, length))

# Fuerza `fsync` del WAL. C: `status_t wal_sync(wal_t*)`.
def wal_sync[origin: MutOrigin](w: MutPointer[Wal, origin]) -> FrameworkStatus:
    return FrameworkStatus(external_call["wal_sync", Int32](w))

# Secuencia actual del WAL. C: `uint64_t wal_seq(const wal_t*)`.
def wal_seq[origin: MutOrigin](w: MutPointer[Wal, origin]) -> UInt64:
    return external_call["wal_seq", UInt64](w)

# Cierra el WAL. C: `void wal_close(wal_t*)`.
def wal_close[origin: MutOrigin](w: MutPointer[Wal, origin]):
    external_call["wal_close", NoneType](w)

# Reproduce el WAL verificando CRC y devuelve el nº de entradas válidas hasta la
# primera corrupta. C: `int wal_replay(const char*, int(*)(const void*,uint32_t,void*), void*)`.
# Aquí se pasa callback NULL (el C lo soporta y sólo cuenta entradas válidas);
# para una reproducción con callback, enlazar el símbolo directamente con un
# callback de ABI C (`@export`).
def wal_replay_count(path: String) -> Int32:
    var c_path = path
    return external_call["wal_replay", Int32](
        c_path.as_c_string_span(), UInt64(0), UInt64(0)
    )

# =============================================================================
# RS-6: golden image de escritura atómica (`golden_*`)
# =============================================================================

# Escritura atómica: `<path>.tmp` + `fsync` + `rename`. C: `status_t golden_save(const char*, const void*, uint32_t)`.
def golden_save[d_origin: MutOrigin](
    path: String, data: MutPointer[UInt8, d_origin], length: UInt32
) -> FrameworkStatus:
    var c_path = path
    return FrameworkStatus(
        external_call["golden_save", Int32](
            c_path.as_c_string_span(), data, length
        )
    )

# Carga la golden image si cabe en `cap`; deja la longitud en `out_len`.
# C: `status_t golden_load(const char*, void*, uint32_t, uint32_t*)`.
def golden_load[o_origin: MutOrigin, l_origin: MutOrigin](
    path: String,
    out_data: MutPointer[UInt8, o_origin],
    cap: UInt32,
    out_len: MutPointer[UInt32, l_origin],
) -> FrameworkStatus:
    var c_path = path
    return FrameworkStatus(
        external_call["golden_load", Int32](
            c_path.as_c_string_span(), out_data, cap, out_len
        )
    )

# CRC-32C de un bloque (0 si `data` es nulo o `len` es 0).
# C: `uint32_t golden_crc(const void*, uint32_t)`.
def golden_crc[d_origin: MutOrigin](
    data: MutPointer[UInt8, d_origin], length: UInt32
) -> UInt32:
    return external_call["golden_crc", UInt32](data, length)

# =============================================================================
# CRC-32C Castagnoli (`crc32c*`)
# =============================================================================

# CRC-32C del backend activo. C: `uint32_t crc32c(const void*, size_t)`.
def crc32c[origin: MutOrigin](
    data: MutPointer[UInt8, origin], length: UInt64
) -> UInt32:
    return external_call["crc32c", UInt32](data, length)

# CRC-32C con semilla inicial. C: `uint32_t crc32c_raw(uint32_t, const void*, size_t)`.
def crc32c_raw[origin: MutOrigin](
    seed: UInt32, data: MutPointer[UInt8, origin], length: UInt64
) -> UInt32:
    return external_call["crc32c_raw", UInt32](seed, data, length)

# CRC-32C por referencia software (slice-by-8). C: `uint32_t crc32c_sw(const void*, size_t)`.
def crc32c_sw[origin: MutOrigin](
    data: MutPointer[UInt8, origin], length: UInt64
) -> UInt32:
    return external_call["crc32c_sw", UInt32](data, length)

# CRC-32C software con semilla. C: `uint32_t crc32c_sw_raw(uint32_t, const void*, size_t)`.
def crc32c_sw_raw[origin: MutOrigin](
    seed: UInt32, data: MutPointer[UInt8, origin], length: UInt64
) -> UInt32:
    return external_call["crc32c_sw_raw", UInt32](seed, data, length)

# Nombre del backend CRC-32C activo. C: `const char* crc32c_active_backend(void)`.
def crc32c_active_backend() -> String:
    var ptr = external_call[
        "crc32c_active_backend", Optional[Pointer[c_char, ImmutAnyOrigin]]
    ]()
    if not ptr:
        return String()
    return _cstring(ptr.value())

# Nombre del backend FEC activo. C: `const char* fec_active_backend(void)`.
def fec_active_backend() -> String:
    var ptr = external_call[
        "fec_active_backend", Optional[Pointer[c_char, ImmutAnyOrigin]]
    ]()
    if not ptr:
        return String()
    return _cstring(ptr.value())

# Autodiagnóstico bit-exacto de todos los backends CRC disponibles. Devuelve el
# nº de fallos y, si `out_first_failing` no es nulo, deja ahí el nombre del
# primer backend que falló (dirección `const char*`, 0 si ninguno).
# C: `uint32_t crc32c_selftest(const char**)`.
def crc32c_selftest[o_origin: MutOrigin](
    out_first_failing: MutPointer[Pointer[c_char, ImmutAnyOrigin], o_origin]
) -> UInt32:
    return external_call["crc32c_selftest", UInt32](out_first_failing)

# Conveniencia: ejecuta el autodiagnóstico descartando el nombre del fallo.
def crc32c_selftest_count() -> UInt32:
    var slot = stack_allocation[1, Pointer[c_char, ImmutAnyOrigin]]()
    return external_call["crc32c_selftest", UInt32](slot)

# Fuerza un backend CRC concreto por nombre. C: `status_t crc32c_force_backend(const char*)`.
def crc32c_force_backend(name: String) -> FrameworkStatus:
    var c_name = name
    return FrameworkStatus(
        external_call["crc32c_force_backend", Int32](c_name.as_c_string_span())
    )

# =============================================================================
# Álgebra de GF(2^8) — polinomio primitivo 0x11D
# =============================================================================

# Producto en GF(2^8). C: `uint8_t gf8_mul(uint8_t, uint8_t)`.
def gf8_mul(a: UInt8, b: UInt8) -> UInt8:
    return external_call["gf8_mul", UInt8](a, b)

# Inverso multiplicativo en GF(2^8). C: `uint8_t gf8_inv(uint8_t)`.
def gf8_inv(a: UInt8) -> UInt8:
    return external_call["gf8_inv", UInt8](a)

# =============================================================================
# FEC Reed-Solomon sistemático RS(N,K) sobre GF(2^8)
# =============================================================================
# Nota ABI: las tablas de punteros (`uint8_t* const*`) se modelan como
# `MutPointer[MutPointer[UInt8, _]]`; el llamador construye la tabla con
# `stack_allocation[K, MutPointer[UInt8, MutAnyOrigin]]` y asigna cada entrada
# al bloque correspondiente (todos los bloques son de `length` bytes).

# Codifica K bloques de datos en N bloqueos (K datos + (N-K) paridades).
# C: `status_t rs_encode(uint8_t k, uint8_t n, const uint8_t* const*, uint8_t* const*, uint32_t)`.
def rs_encode[d_origin: MutOrigin, p_origin: MutOrigin](
    k: UInt8,
    n: UInt8,
    data_ptrs: MutPointer[MutPointer[UInt8, MutAnyOrigin], d_origin],
    parity_ptrs: MutPointer[MutPointer[UInt8, MutAnyOrigin], p_origin],
    length: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["rs_encode", Int32](k, n, data_ptrs, parity_ptrs, length)
    )

# Decodifica borrados: reconstruye los datos ausentes (`present[i] == false`).
# C: `status_t rs_decode(uint8_t k, uint8_t n, uint8_t* const*, const bool*, uint32_t)`.
def rs_decode[b_origin: MutOrigin, p_origin: MutOrigin](
    k: UInt8,
    n: UInt8,
    blocks_ptrs: MutPointer[MutPointer[UInt8, MutAnyOrigin], b_origin],
    present: MutPointer[Bool, p_origin],
    length: UInt32,
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["rs_decode", Int32](k, n, blocks_ptrs, present, length)
    )

# =============================================================================
# Sonda de verificación del layout ABI
# =============================================================================

# Verifica en tiempo de compilación que los espejos coinciden con sizeof() de C.
def _assert_abi_layouts():
    comptime assert size_of[Snapshot]() == SNAPSHOT_SIZE_BYTES, (
        "Snapshot no coincide con sizeof(snapshot_t) == 32"
    )
    comptime assert size_of[Wal]() == WAL_SIZE_BYTES, (
        "Wal no coincide con sizeof(wal_t) == 280"
    )
