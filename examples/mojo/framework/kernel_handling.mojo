# =============================================================================
# Kernel Handling — Capa FFI real sobre `libtuxwarp.so`
#
# Cubre la introspección y configuración del kernel para tiempo real
# determinista, contra los símbolos reales exportados:
#   - F4/F5: `kernel_get_info5` (aislamiento de CPU, topología, frecuencia).
#   - kernel.h: `kernel_probe`/`kernel_print`/`kernel_summary`/`kernel_is_supported`.
#   - RT-1: `sched_*` (SCHED_DEADLINE, SCHED_FIFO, afinidad, aislamiento).
#   - HW: `irq_*` (afinidad de IRQ), `smi_*` (System Management Interrupt),
#         `power_*` (C-states/DMA latency, governor, turbo),
#         `dram_refresh_monitor_*`.
#
# Diseño determinista:
#   * Sin asignación dinámica: los espejos de structs C los reserva el llamador
#     con `stack_allocation` y se pasan por `MutPointer`/`Pointer`.
#   * Los espejos respetan el layout ABI exacto de C (relleno explícito + sonda
#     `comptime assert` en `_assert_abi_layouts`).
#   * `cpu_set_t` (glibc x86_64) es `unsigned long[16]` == 128 bytes; se modela
#     como `Array[UInt64, 16]` y se manipula con `cpu_set_*`.
#
# Sintaxis verificada contra Mojo 1.2.0.
# =============================================================================

from std.ffi import CStringSpan, c_char, external_call
from std.memory import MutPointer, Pointer, stack_allocation
from std.origin import ImmutAnyOrigin, MutOrigin
from std.sys import size_of

from framework_types import FrameworkStatus

# =============================================================================
# Constantes ABI (espejo de los headers C)
# =============================================================================

# Rango de kernels soportado (kernel.h).
comptime KERNEL_MIN_MAJOR = UInt32(5)
comptime KERNEL_PREFERRED_MAJOR = UInt32(7)

# Capacidad de las máscaras de CPU (kernel_info.h / libtuxwarp.h).
comptime MAX_F5_CPUS = 32
comptime MAX_CPUS = 16

# Bytes de `cpu_set_t` en glibc (16 * sizeof(unsigned long)).
comptime CPU_SET_BYTES = 128

# Tamaños ABI sondeados con la .so real.
comptime KERNEL_INFO_F5_SIZE_BYTES = 176
comptime KERNEL_INFO_SIZE_BYTES = 296
comptime ISOLATION_SIZE_BYTES = 76
comptime DEADLINE_ATTR_SIZE_BYTES = 32
comptime IRQ_INFO_SIZE_BYTES = 208
comptime IRQ_TABLE_SIZE_BYTES = 16
comptime SMI_INFO_SIZE_BYTES = 24
comptime POWER_DMA_SIZE_BYTES = 8
comptime DRAM_MON_SIZE_BYTES = 16

# =============================================================================
# Espejos ABI de structs C
# =============================================================================

# Espejo de `cpu_set_t` (128 bytes): 16 palabras de 64 bits.
@fieldwise_init
struct CpuSet(Copyable, Movable):
    var slots: Array[UInt64, 16]

    def __init__(out self):
        self.slots = Array[UInt64, 16](fill=UInt64(0))

# Espejo exacto de `kernel_info_f5_t` (176 bytes).
@fieldwise_init
struct KernelInfoF5(Copyable, Movable):
    # true si `isolcpus=` estaba en la cmdline del kernel
    var isolcpus_active: Bool
    # Relleno hasta `isolated_cpu_count` (offset 4)
    var _pad0: Array[UInt8, 3]
    # Número de CPUs aisladas
    var isolated_cpu_count: UInt32
    # Máscara de CPUs aisladas (hasta 32)
    var isolated_cpus: Array[UInt32, MAX_F5_CPUS]
    # Frecuencia de CPU (MHz; 0 = sin detectar)
    var cpu_frequency_mhz: UInt32
    # Tamaño de línea de caché (bytes)
    var cache_line_size: UInt32
    # CPUs online
    var num_online_cpus: UInt32
    # Hyper-threading/SMT activo
    var hyperthreading_enabled: Bool
    # Relleno hasta `numa_node` (offset 152)
    var _pad1: Array[UInt8, 3]
    # Nodo NUMA (-1 = desconocido/único)
    var numa_node: Int32
    # nohz_full= en cmdline
    var nohz_full: Bool
    # rcu_nocbs= en cmdline
    var rcu_nocbs: Bool
    # PREEMPT_RT activo
    var preempt_rt: Bool
    # Relleno hasta `support_level` (offset 160)
    var _pad2: Array[UInt8, 1]
    # Nivel de soporte (0=none, 1=basic, 2=RT, 3=full)
    var support_level: UInt32
    # Relleno hasta `timestamp_frequency_ns` (offset 168)
    var _pad3: Array[UInt8, 4]
    # Frecuencia del timestamp en ns (típ. 1e9)
    var timestamp_frequency_ns: UInt64

    def __init__(out self):
        self.isolcpus_active = False
        self._pad0 = Array[UInt8, 3](fill=UInt8(0))
        self.isolated_cpu_count = 0
        self.isolated_cpus = Array[UInt32, MAX_F5_CPUS](fill=UInt32(0))
        self.cpu_frequency_mhz = 0
        self.cache_line_size = 0
        self.num_online_cpus = 0
        self.hyperthreading_enabled = False
        self._pad1 = Array[UInt8, 3](fill=UInt8(0))
        self.numa_node = -1
        self.nohz_full = False
        self.rcu_nocbs = False
        self.preempt_rt = False
        self._pad2 = Array[UInt8, 1](fill=UInt8(0))
        self.support_level = 0
        self._pad3 = Array[UInt8, 4](fill=UInt8(0))
        self.timestamp_frequency_ns = 0

# Espejo exacto de `kernel_info_t` (296 bytes, de kernel.h).
@fieldwise_init
struct KernelInfo(Copyable, Movable):
    var major: UInt32
    var minor: UInt32
    var patch: UInt32
    # uname -r
    var release: Array[UInt8, 128]
    var preempt_rt: Bool
    var isolcpus: Bool
    var nohz_full: Bool
    var rcu_nocbs: Bool
    var cmdline_cached: Bool
    var eevdf: Bool
    var sched_ext: Bool
    var io_uring: Bool
    var af_xdp: Bool
    var sched_deadline: Bool
    var sched_ext_enabled: Bool
    var memfd_secret: Bool
    var support_level: UInt32
    # Relleno hasta `isolated_cpus` (offset 160)
    var _pad0: Array[UInt8, 4]
    var isolated_cpus: CpuSet
    var isolated_cpu_count: UInt32
    # Relleno de cola hasta 296 bytes
    var _pad1: Array[UInt8, 4]

    def __init__(out self):
        self.major = 0
        self.minor = 0
        self.patch = 0
        self.release = Array[UInt8, 128](fill=UInt8(0))
        self.preempt_rt = False
        self.isolcpus = False
        self.nohz_full = False
        self.rcu_nocbs = False
        self.cmdline_cached = False
        self.eevdf = False
        self.sched_ext = False
        self.io_uring = False
        self.af_xdp = False
        self.sched_deadline = False
        self.sched_ext_enabled = False
        self.memfd_secret = False
        self.support_level = 0
        self._pad0 = Array[UInt8, 4](fill=UInt8(0))
        self.isolated_cpus = CpuSet()
        self.isolated_cpu_count = 0
        self._pad1 = Array[UInt8, 4](fill=UInt8(0))

# Espejo exacto de `isolation_t` (76 bytes, de tuxwarp_sched.h).
@fieldwise_init
struct Isolation(Copyable, Movable):
    var isolcpus: Bool
    var nohz_full: Bool
    var rcu_nocbs: Bool
    # Relleno hasta `num_isolated` (offset 4)
    var _pad0: Array[UInt8, 1]
    var num_isolated: UInt32
    var isolated: Array[Int32, MAX_CPUS]
    var strict_ok: Bool
    # Relleno de cola hasta 76 bytes
    var _pad1: Array[UInt8, 3]

    def __init__(out self):
        self.isolcpus = False
        self.nohz_full = False
        self.rcu_nocbs = False
        self._pad0 = Array[UInt8, 1](fill=UInt8(0))
        self.num_isolated = 0
        self.isolated = Array[Int32, MAX_CPUS](fill=Int32(0))
        self.strict_ok = False
        self._pad1 = Array[UInt8, 3](fill=UInt8(0))

# Espejo exacto de `deadline_attr_t` (32 bytes).
@fieldwise_init
struct DeadlineAttr(Copyable, Movable):
    # Presupuesto de ejecución por periodo (ns)
    var runtime_ns: UInt64
    # Deadline relativo al periodo (ns)
    var deadline_ns: UInt64
    # Periodo (ns)
    var period_ns: UInt64
    # CPU de afinidad (-1 = sin fijación)
    var cpu: Int32
    # Relleno de cola hasta 32 bytes
    var _pad0: Array[UInt8, 4]

    def __init__(out self):
        self.runtime_ns = 0
        self.deadline_ns = 0
        self.period_ns = 0
        self.cpu = -1
        self._pad0 = Array[UInt8, 4](fill=UInt8(0))

# Espejo exacto de `irq_info_t` (208 bytes).
@fieldwise_init
struct IrqInfo(Copyable, Movable):
    var irq: Int32
    var name: Array[UInt8, 64]
    # Relleno hasta `affinity` (offset 72, alineado a 8)
    var _pad0: Array[UInt8, 4]
    var affinity: CpuSet
    var count: UInt64

    def __init__(out self):
        self.irq = 0
        self.name = Array[UInt8, 64](fill=UInt8(0))
        self._pad0 = Array[UInt8, 4](fill=UInt8(0))
        self.affinity = CpuSet()
        self.count = 0

# Espejo exacto de `irq_table_t` (16 bytes). El puntero `irqs` se guarda como
# dirección cruda (los campos de struct no pueden exponer orígenes).
@fieldwise_init
struct IrqTable(Copyable, Movable):
    var irqs: UInt64
    var count: UInt32
    var capacity: UInt32

    def __init__(out self):
        self.irqs = 0
        self.count = 0
        self.capacity = 0

# Espejo exacto de `smi_info_t` (24 bytes).
@fieldwise_init
struct SmiInfo(Copyable, Movable):
    var smi_count: UInt64
    var smi_count_delta: UInt64
    var msr_available: Bool
    var acpi_available: Bool
    # Relleno de cola hasta 24 bytes
    var _pad0: Array[UInt8, 6]

    def __init__(out self):
        self.smi_count = 0
        self.smi_count_delta = 0
        self.msr_available = False
        self.acpi_available = False
        self._pad0 = Array[UInt8, 6](fill=UInt8(0))

# Espejo exacto de `power_dma_latency_handle_t` (8 bytes).
@fieldwise_init
struct PowerDmaLatencyHandle(Copyable, Movable):
    # fd de /dev/cpu_dma_latency (-1 si cerrado)
    var fd: Int32
    # Valor previo de latencia (ns)
    var previous_ns: UInt32

    def __init__(out self):
        self.fd = -1
        self.previous_ns = 0

# Espejo exacto de `dram_refresh_monitor_t` (16 bytes).
@fieldwise_init
struct DramRefreshMonitor(Copyable, Movable):
    var estimated_period_ns: UInt64
    var last_refresh_estimate_ns: UInt64

    def __init__(out self):
        self.estimated_period_ns = 0
        self.last_refresh_estimate_ns = 0

# =============================================================================
# Utilidades internas
# =============================================================================

# Convierte un `const char*` de C en `String` de Mojo.
def _cstring(ptr: Pointer[c_char, ImmutAnyOrigin]) -> String:
    return String(unsafe_from_utf8=CStringSpan(unsafe_from_ptr=ptr).as_bytes())

# --- Manipulación de `cpu_set_t` (equivalente a CPU_SET/CPU_ISSET) ---

# Conjunto de CPUs vacío.
def cpu_set_empty() -> CpuSet:
    return CpuSet()

# Añade `cpu` al conjunto.
def cpu_set_add(mut cs: CpuSet, cpu: Int) -> Bool:
    if cpu < 0 or cpu >= CPU_SET_BYTES * 8:
        return False
    cs.slots[cpu // 64] |= UInt64(1) << UInt64(cpu % 64)
    return True

# ¿Está `cpu` en el conjunto?
def cpu_set_contains(cs: CpuSet, cpu: Int) -> Bool:
    if cpu < 0 or cpu >= CPU_SET_BYTES * 8:
        return False
    return (cs.slots[cpu // 64] & (UInt64(1) << UInt64(cpu % 64))) != 0

# =============================================================================
# F5: información de kernel (kernel_get_info5)
# =============================================================================

# Rellena `info` con información de kernel/hardware FFI-safe.
# C: `status_t kernel_get_info5(kernel_info_f5_t*)`.
def kernel_get_info5[
    origin: MutOrigin
](info: MutPointer[KernelInfoF5, origin]) -> FrameworkStatus:
    return FrameworkStatus(external_call["kernel_get_info5", Int32](info))

# Conveniencia: sondea el kernel y devuelve la información por valor.
# Reserva el espejo en la pila (setup, no en la ruta caliente).
def probe_kernel_info5() -> Tuple[FrameworkStatus, KernelInfoF5]:
    var slot = stack_allocation[1, KernelInfoF5]()
    var status = FrameworkStatus(external_call["kernel_get_info5", Int32](slot))
    return (status, slot[unsafe_offset=0].copy())

# ¿Está `cpu` en la lista de CPUs aisladas de `info`? (consulta pura)
def kernel_cpu_isolated(info: KernelInfoF5, cpu: UInt32) -> Bool:
    for i in range(Int(info.isolated_cpu_count)):
        if i >= MAX_F5_CPUS:
            break
        if info.isolated_cpus[i] == cpu:
            return True
    return False

# Resumen legible de la información F5 (para logging estructurado).
# Nota: Mojo 1.2 no admite f-strings; se usa el constructor variádico
# `String(...)`, que acepta cualquier valor que conforme al trait `Writable`
# (los enteros y `Bool` lo hacen). No se usa en la ruta caliente.
def kernel_info5_summary(info: KernelInfoF5) -> String:
    return String(
        "CPUs online: ", info.num_online_cpus, "\n",
        "Frecuencia CPU: ", info.cpu_frequency_mhz, " MHz\n",
        "Linea de cache: ", info.cache_line_size, " bytes\n",
        "NUMA node: ", info.numa_node, "\n",
        "Hyper-threading: ", info.hyperthreading_enabled, "\n",
        "Isolcpus: ", info.isolcpus_active, " (", info.isolated_cpu_count,
        " CPUs)\n",
        "nohz_full: ", info.nohz_full, "\n",
        "rcu_nocbs: ", info.rcu_nocbs, "\n",
        "preempt_rt: ", info.preempt_rt, "\n",
        "Support level: ", info.support_level, "\n",
        "Timestamp freq: ", info.timestamp_frequency_ns, " Hz\n",
    )

# =============================================================================
# kernel.h: sondeo y validación del kernel
# =============================================================================

# Sondea el kernel para tiempo real. C: `status_t kernel_probe(kernel_info_t*)`.
# Requiere el espejo `KernelInfo` (296 bytes) reservado por el llamador.
def kernel_probe[origin: MutOrigin](
    info: MutPointer[KernelInfo, origin]
) -> FrameworkStatus:
    return FrameworkStatus(external_call["kernel_probe", Int32](info))

# Imprime el informe del kernel. C: `void kernel_print(const kernel_info_t*)`.
def kernel_print[origin: MutOrigin](info: MutPointer[KernelInfo, origin]):
    external_call["kernel_print", NoneType](info)

# Escribe un resumen en `buf` (hasta `len` bytes); devuelve el nº escrito.
# C: `int kernel_summary(const kernel_info_t*, char*, size_t)`.
def kernel_summary[origin: MutOrigin, b_origin: MutOrigin](
    info: MutPointer[KernelInfo, origin],
    buf: MutPointer[UInt8, b_origin],
    length: UInt64,
) -> Int32:
    return external_call["kernel_summary", Int32](info, buf, length)

# ¿Kernel soportado? C: `bool kernel_is_supported(const kernel_info_t*)`.
def kernel_is_supported[origin: MutOrigin](
    info: MutPointer[KernelInfo, origin]
) -> Bool:
    return external_call["kernel_is_supported", Bool](info)

# =============================================================================
# RT-1: planificación de tiempo real (sched_*)
# =============================================================================

# ¿El kernel soporta SCHED_DEADLINE? C: `bool sched_deadline_supported(void)`.
def sched_deadline_supported() -> Bool:
    return external_call["sched_deadline_supported", Bool]()

# Aplica SCHED_DEADLINE al hilo actual.
# C: `status_t sched_set_deadline_current(const deadline_attr_t*)`.
def sched_set_deadline_current[origin: MutOrigin](
    attr: MutPointer[DeadlineAttr, origin]
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["sched_set_deadline_current", Int32](attr)
    )

# Aplica SCHED_FIFO con prioridad [1..99] al hilo actual.
# C: `status_t sched_set_fifo_current(int)`.
def sched_set_fifo_current(priority: Int32) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["sched_set_fifo_current", Int32](priority)
    )

# Fija la afinidad del hilo actual a `cpu`. C: `status_t sched_set_affinity_current(int)`.
def sched_set_affinity_current(cpu: Int32) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["sched_set_affinity_current", Int32](cpu)
    )

# Sondea el aislamiento de CPU. C: `status_t sched_isolation_probe(isolation_t*)`.
def sched_isolation_probe[
    origin: MutOrigin
](iso: MutPointer[Isolation, origin]) -> FrameworkStatus:
    return FrameworkStatus(external_call["sched_isolation_probe", Int32](iso))

# ¿Está `cpu` aislado según `iso`? C: `bool sched_cpu_is_isolated(const isolation_t*, int)`.
def sched_cpu_is_isolated[origin: MutOrigin](
    iso: MutPointer[Isolation, origin], cpu: Int32
) -> Bool:
    return external_call["sched_cpu_is_isolated", Bool](iso, cpu)

# Imprime el estado de aislamiento. C: `void sched_isolation_print(const isolation_t*)`.
def sched_isolation_print[origin: MutOrigin](iso: MutPointer[Isolation, origin]):
    external_call["sched_isolation_print", NoneType](iso)

# Rango de CPUs disponibles. C: `int sched_online_cpus(void)`.
def sched_online_cpus() -> Int32:
    return external_call["sched_online_cpus", Int32]()

# =============================================================================
# IRQ: afinidad de interrupciones (irq_*)
# =============================================================================

# Inicializa la tabla leyendo /proc/interrupts. C: `status_t irq_table_init(irq_table_t*)`.
def irq_table_init[
    origin: MutOrigin
](table: MutPointer[IrqTable, origin]) -> FrameworkStatus:
    return FrameworkStatus(external_call["irq_table_init", Int32](table))

# Libera los recursos de la tabla. C: `void irq_table_destroy(irq_table_t*)`.
def irq_table_destroy[origin: MutOrigin](table: MutPointer[IrqTable, origin]):
    external_call["irq_table_destroy", NoneType](table)

# Mueve los IRQ no-temporizador fuera de las CPUs aisladas; devuelve el nº movido.
# C: `uint32_t irq_move_away_from_isolated(const irq_table_t*, const cpu_set_t*)`.
def irq_move_away_from_isolated[origin: MutOrigin, i_origin: MutOrigin](
    table: MutPointer[IrqTable, origin],
    isolated: MutPointer[CpuSet, i_origin],
) -> UInt32:
    return external_call["irq_move_away_from_isolated", UInt32](
        table, isolated
    )

# Fija la afinidad de un IRQ. C: `status_t irq_set_affinity(int, const cpu_set_t*)`.
def irq_set_affinity[t_origin: MutOrigin](
    irq: Int32, target: MutPointer[CpuSet, t_origin]
) -> FrameworkStatus:
    return FrameworkStatus(external_call["irq_set_affinity", Int32](irq, target))

# Lee la afinidad actual de un IRQ. C: `status_t irq_get_affinity(int, cpu_set_t*)`.
def irq_get_affinity[o_origin: MutOrigin](
    irq: Int32, out_affinity: MutPointer[CpuSet, o_origin]
) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["irq_get_affinity", Int32](irq, out_affinity)
    )

# Imprime la tabla de IRQs. C: `void irq_table_print(const irq_table_t*)`.
def irq_table_print[origin: MutOrigin](table: MutPointer[IrqTable, origin]):
    external_call["irq_table_print", NoneType](table)

# =============================================================================
# SMI: System Management Interrupt (smi_*)
# =============================================================================

# Inicializa la detección de SMI. C: `status_t smi_init(smi_info_t*)`.
def smi_init[origin: MutOrigin](
    info: MutPointer[SmiInfo, origin]
) -> FrameworkStatus:
    return FrameworkStatus(external_call["smi_init", Int32](info))

# Lee los contadores actuales de SMI. C: `status_t smi_read(smi_info_t*)`.
def smi_read[origin: MutOrigin](
    info: MutPointer[SmiInfo, origin]
) -> FrameworkStatus:
    return FrameworkStatus(external_call["smi_read", Int32](info))

# Imprime la información de SMI. C: `void smi_print(const smi_info_t*)`.
def smi_print[origin: MutOrigin](info: MutPointer[SmiInfo, origin]):
    external_call["smi_print", NoneType](info)

# =============================================================================
# Power: latencia DMA, governor y turbo (power_*)
# =============================================================================

# Bloquea C-states profundos escribiendo 0 en /dev/cpu_dma_latency.
# C: `status_t power_dma_latency_lock(power_dma_latency_handle_t*)`.
def power_dma_latency_lock[
    origin: MutOrigin
](handle: MutPointer[PowerDmaLatencyHandle, origin]) -> FrameworkStatus:
    return FrameworkStatus(
        external_call["power_dma_latency_lock", Int32](handle)
    )

# Libera el bloqueo (cierra el fd). C: `void power_dma_latency_unlock(power_dma_latency_handle_t*)`.
def power_dma_latency_unlock[
    origin: MutOrigin
](handle: MutPointer[PowerDmaLatencyHandle, origin]):
    external_call["power_dma_latency_unlock", NoneType](handle)

# Latencia DMA permitida actualmente (ns). C: `uint32_t power_dma_latency_current_ns(void)`.
def power_dma_latency_current_ns() -> UInt32:
    return external_call["power_dma_latency_current_ns", UInt32]()

# Configura el governor de frecuencia de todos los CPUs online.
# C: `status_t power_set_governor(const char*)`.
def power_set_governor(governor: String) -> FrameworkStatus:
    var c_gov = governor
    return FrameworkStatus(
        external_call["power_set_governor", Int32](c_gov.as_c_string_span())
    )

# Governor actual del CPU 0 (vacío si no disponible).
# C: `const char* power_get_governor(void)` (puede devolver NULL).
def power_get_governor() -> String:
    var ptr = external_call[
        "power_get_governor", Optional[Pointer[c_char, ImmutAnyOrigin]]
    ]()
    if not ptr:
        return String()
    return _cstring(ptr.value())

# Desactiva turbo boost / P-state boost. C: `status_t power_disable_turbo(void)`.
def power_disable_turbo() -> FrameworkStatus:
    return FrameworkStatus(external_call["power_disable_turbo", Int32]())

# true si el throttling RT del kernel está activo (seguro).
# C: `bool power_rt_throttling_active(void)`.
def power_rt_throttling_active() -> Bool:
    return external_call["power_rt_throttling_active", Bool]()

# Máximo de hilos RT seguros (deja >= 2 CPUs al SO).
# C: `uint32_t power_max_safe_rt_threads(uint32_t, uint32_t)`.
def power_max_safe_rt_threads(
    total_cpus: UInt32, isolated_count: UInt32
) -> UInt32:
    return external_call[
        "power_max_safe_rt_threads", UInt32
    ](total_cpus, isolated_count)

# =============================================================================
# DRAM refresh (aproximado)
# =============================================================================

# Inicializa el monitor. C: `void dram_refresh_monitor_init(dram_refresh_monitor_t*)`.
def dram_refresh_monitor_init[origin: MutOrigin](
    m: MutPointer[DramRefreshMonitor, origin]
):
    external_call["dram_refresh_monitor_init", NoneType](m)

# ¿El timestamp cae en una ventana de refresh probable?
# C: `bool dram_refresh_monitor_check(const dram_refresh_monitor_t*, uint64_t)`.
def dram_refresh_monitor_check[origin: MutOrigin](
    m: MutPointer[DramRefreshMonitor, origin], timestamp_ns: UInt64
) -> Bool:
    return external_call["dram_refresh_monitor_check", Bool](
        m, timestamp_ns
    )

# =============================================================================
# Sonda de verificación del layout ABI
# =============================================================================

# Verifica en tiempo de compilación que los espejos coinciden con sizeof() de C.
def _assert_abi_layouts():
    comptime assert size_of[CpuSet]() == CPU_SET_BYTES, (
        "CpuSet no coincide con sizeof(cpu_set_t) == 128"
    )
    comptime assert size_of[KernelInfoF5]() == KERNEL_INFO_F5_SIZE_BYTES, (
        "KernelInfoF5 no coincide con sizeof(kernel_info_f5_t) == 176"
    )
    comptime assert size_of[KernelInfo]() == KERNEL_INFO_SIZE_BYTES, (
        "KernelInfo no coincide con sizeof(kernel_info_t) == 296"
    )
    comptime assert size_of[Isolation]() == ISOLATION_SIZE_BYTES, (
        "Isolation no coincide con sizeof(isolation_t) == 76"
    )
    comptime assert size_of[DeadlineAttr]() == DEADLINE_ATTR_SIZE_BYTES, (
        "DeadlineAttr no coincide con sizeof(deadline_attr_t) == 32"
    )
    comptime assert size_of[IrqInfo]() == IRQ_INFO_SIZE_BYTES, (
        "IrqInfo no coincide con sizeof(irq_info_t) == 208"
    )
    comptime assert size_of[IrqTable]() == IRQ_TABLE_SIZE_BYTES, (
        "IrqTable no coincide con sizeof(irq_table_t) == 16"
    )
    comptime assert size_of[SmiInfo]() == SMI_INFO_SIZE_BYTES, (
        "SmiInfo no coincide con sizeof(smi_info_t) == 24"
    )
    comptime assert size_of[PowerDmaLatencyHandle]() == POWER_DMA_SIZE_BYTES, (
        "PowerDmaLatencyHandle no coincide con sizeof(power_dma_latency_handle_t) == 8"
    )
    comptime assert size_of[DramRefreshMonitor]() == DRAM_MON_SIZE_BYTES, (
        "DramRefreshMonitor no coincide con sizeof(dram_refresh_monitor_t) == 16"
    )
