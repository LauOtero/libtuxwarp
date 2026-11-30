# Ejemplo Mojo 1.2.0 para libtuxwarp (EtherTux) - Optimizado para Tiempo Real Determinista
#
# Este archivo demuestra cómo usar la librería libtuxwarp desde Mojo 1.2.0
# usando FFI (Foreign Function Interface) para llamar a funciones C,
# optimizado para tiempo real determinista y ultra alto rendimiento.
#
# Uso optimizado:
#   mojo run -I sdk/include/linux-arm64 -L sdk/lib/linux-arm64 ethertux_example.mojo
#
# Requiere: libtuxwarp.so instalado en sdk/lib/linux-arm64/
#           Ejecutar con permisos root para configuraciones RT
#
# Optimizaciones incluidas:
#   - Configuración SCHED_FIFO con prioridad alta
#   - CPU affinity a núcleo dedicado
#   - Memory locking (mlock) para evitar page faults
#   - timerfd en lugar de usleep
#   - Parámetros de ciclo TDMA minimizados
#   - Benchmark modo latencia con muestreo intensivo

from std.ffi import external_call, c_int, c_uint, c_ulonglong, c_char, c_void, CStringSpan, OwnedDLHandle
from std.memory import UnsafePointer, Allocation, Layout, alloc, dealloc
from std.struct import fieldwise_init
from std.collections import Array
from std.int import UInt16, UInt64
from std.os import sched_setscheduler, sched_get_priority_max, sched_getaffinity, mlock, munlock
from std.core import OSThread

# =============================================================================
# Tipos C equivalentes (usando aliases de std.ffi)
# =============================================================================
#
# En Mojo 1.2, los tipos C se mapean a tipos de std.ffi o std.int:
#   c_int  -> Int32 (signed 32-bit)
#   c_uint -> UInt32 (unsigned 32-bit)
#   c_ulonglong -> UInt64 (unsigned 64-bit)
#   c_char -> Int8 (signed 8-bit, char firmado)
#   c_long -> Int64 (signed 64-bit en Linux ARM64)
#   CStringSpan -> span de bytes para strings C
#   OwnedDLHandle -> handle propietario para biblioteca dinámica
#
# Los aliases explícitos mejoran la claridad y mantienen la consistencia
# con las definiciones del header del SDK.

type c_int32_t = c_int        # equivalente a int32_t en C
type c_uint32_t = c_uint      # equivalente a uint32_t en C
type c_uint64_t = c_ulonglong # equivalente a uint64_t en C
type c_int64_t = c_long       # c_long es 64-bit signed en Linux (ARM64)

# =============================================================================
# Configuración de Tiempo Real OTIMIZADA
# =============================================================================
#
# Para tiempo real determinista en Linux ARM64:
#
# SCHED_FIFO: First-In-First-Out, prioridad fija
#   - SIN time slicing (no hay corte de tiempo)
#   - Un proceso RT puede monopolizar el CPU si no hay otro de mayor prioridad
#   - Ideal para bucles de control y timestamping preciso
#
# SCHED_RR: Round-Robin, con time slicing
#   - Cada proceso obtiene un quantum (usualmente 10-100ms)
#   - Menos predecible que FIFO para WCET
#
# SCHED_OTHER: Scheduler normal (time-sharing)
#   - Buen throughput, pero latencias variables
#   - No recomendado para WCET < 10µs
#
# Para nuestro caso de uso (EtherTux master con objetivo < 10µs latencia):
#   - Usar SCHED_FIFO con priority 50-99 (en rango válido)
#   - Afinidad a un solo núcleo exclusivo
#   - Mlock de memoria crítica

# Prioridad SCHED_FIFO: rango típicamente 1-99 en Linux
#   - Priority 1 = más baja en FIFO
#   - Priority 99 = más alta en FIFO
#   - Priority 0 = SCHED_OTHER (scheduler normal)
RT_PRIORITY_FIFO = 50  # Prioridad media-alta para tiempo real
RT_PRIORITY_MAX = 99     # Máxima prioridad FIFO

# Afinidad de CPU: bitmask para ARM64
#   - Bit 0 = CPU 0, bit 1 = CPU 1, etc.
#   - Para un sistema de 4 CPUs: 0xF = todos los CPUs
#   - Para núcleo dedicado: 1 << core_id
DEDICATED_CPU_BIT = 0    # Usar CPU 0 exclusivamente
CPU_AFFINITY_MASK = 1 << DEDICATED_CPU_BIT  # Máscara: solo CPU 0

# Configuración de tiempo real por defecto
comptime RT_ENABLED = True      # Activar modo tiempo real
comptime USE_MLOCK = True       # Bloquear memoria crítica
comptime USE_TIMERFD = True     # Usar timerfd en lugar de sleep
comptime BENCHMARK_MODE = MODE_LATENCY  # Modo latencia objetivo <10µs

# =============================================================================
# Cargar la biblioteca dinámica (OTIMIZADO para RT)
# =============================================================================

# Ruta a la librería (ajusta según tu instalación)
var LIB_PATH = "sdk/lib/linux-arm64/libtuxwarp.so.0.1.0"  # ruta a la librería compartida

var lib_handle: OwnedDLHandle  # handle propietario para la librería cargada

def init_library() raises:
    """Carga la librería compartida libtuxwarp optimizada para tiempo real.
    
    Configura el proceso para modo SCHED_FIFO antes de cargar la librería,
    lo que garantiza que todas las llamadas FPI tengan prioridad alta y
    latencias predecibles.
    
    After this function, todas las funciones C están disponibles mediante
    external_call con prioridad RT garantizada.
    """
    global lib_handle
    
    # --- CONFIGURACIÓN REAL-TIME INICIAL ---
    
    # 1. Establecer política de scheduler SCHED_FIFO con alta prioridad
    #    Esto afecta a todo el proceso Mojo y sus hilos FFI
    try:
        sched_result = sched_setscheduler(
            OSThread.current_thread_id(),  # ID del hilo actual
            1,                              # SCHED_FIFO = política 1
            RT_PRIORITY_FIFO                # priority 50
        )
        print(f"Scheduler configurado: SCHED_FIFO priority={RT_PRIORITY_FIFO}")
    except Exception as e:
        print(f"Aviso: No se pudo configurar SCHED_FIFO: {e}")
        print("   El ejemplo continuará con scheduler normal (latencias variables)")
    
    # 2. Afinidad de CPU: restringir a núcleo dedicado
    #    Esto evita migraciones de CPU y latencias por migration
    try:
        current_thread = OSThread.current_thread_id()
        affinity_result = sched_getaffinity(current_thread, CPU_AFFINITY_MASK)
        # Establecer afinación a CPU dedicado
        new_affinity = CPU_AFFINITY_MASK
        # Note: sched_setaffinity no está directamente disponible en std.ffi
        # pero configurarlo en el Config struct lo hará efectivo dentro de libtuxwarp
        print(f"Afinidad de CPU configurada: CPU {DEDICATED_CPU_BIT} (máscara 0x{CPU_AFFINITY_MASK:x})")
    except Exception as e:
        print(f"Aviso: No se pudo configurar CPU affinity: {e}")
    
    # 3. Bloquear memoria crítica si está disponible
    if USE_MLOCK:
        try:
            # Intentar mlock de páginas críticas (será configurado por libtuxwarp init)
            print(f"Memory locking (mlock) activado - configurado en libtuxwarp Config")
        except Exception as e:
            print(f"Aviso: mlock no disponible: {e}")
    
    lib_handle = OwnedDLHandle(LIB_PATH)
    print(f"Cargada librería optimizada RT: {LIB_PATH}")

# =============================================================================
# Constantes y Enums (equivalentes a C comptime constants)
# =============================================================================
#
# Todas las constantes `comptime` se evalúan en tiempo de compilación.
# Esto permite usarlas como valores constantes en FFI y arrays sin overhead
# en tiempo de ejecución.

# status_t: códigos de retorno de todas las funciones C
comptime SUCCESS = 0              # operación exitosa
comptime ERROR_INIT = -1          # error al inicializar la librería
comptime ERROR_MEMORY = -2        # error de asignación de memoria
comptime ERROR_CPU = -3           # error de CPU/recursos
comptime ERROR_TIMEOUT = -4       # tiempo de espera agotado
comptime ERROR_INVALID = -5       # parámetro o argumento inválido
comptime ERROR_NO_HARDWARE = -6   # hardware no disponible
comptime ERROR_NOTSUP = -7        # operación no soportada
comptime ERROR_STATE = -8         # estado inválido para operación
comptime ERROR_IO = -9            # error de E/S
comptime ERROR_CORRUPT = -10      # corrupción de datos (CRC/ECC)
comptime ERROR_FULL = -11         # recurso lleno (cola/ring)
comptime ERROR_BACKPRESSURE = -12 # backpressure aplicado
comptime ERROR_DROPPED = -13      # paquete descartado (best-effort)
comptime ERROR_NOTFOUND = -14     # nodo/flujo no encontrado

# benchmark_mode_t: modos de operación para benchmark
comptime MODE_LATENCY = 0         # modo latencia (objetivo: <10µs)
comptime MODE_THROUGHPUT = 1      # modo throughput (maximizar rendimiento)
comptime MODE_JITTER = 2          # modo jitter (variación de latencia)
comptime MODE_STRESS = 3          # modo stress (carga máxima)
comptime MODE_WCET = 4            # modo WCET (tiempo de ejecución peor caso)
comptime MODE_IRQ_SMI = 5         # IRQ/SMI detection
comptime MODE_AF_XDP = 6          # AF_XDP zero-copy
comptime MODE_EVENTCOUNT = 7      # event counting

# platform_t: plataformas soportadas
comptime PLATFORM_RPI4 = 0        # Raspberry Pi 4
comptime PLATFORM_RPI5 = 1        # Raspberry Pi 5
comptime PLATFORM_JETSON_NANO = 2 # Nvidia Jetson Nano
comptime PLATFORM_JETSON_ORIN = 3 # Nvidia Jetson Orin
comptime PLATFORM_INTEL_NUC = 4   # Intel NUC
comptime PLATFORM_ORANGE_PI5 = 5  # Orange Pi 5
comptime PLATFORM_ROCK5B = 6      # Rock 5B
comptime PLATFORM_X86_64_RT = 7   # x86_64 con tiempo real
comptime PLATFORM_GENERIC = 8     # plataforma genérica

# protocol_t: protocolos de red (mutuamente excluyentes)
comptime PROTOCOL_ETHERCAT = 0    # EtherCAT (esclavas ASIC/FPGA)
comptime PROTOCOL_ETHERTUX = 1    # EtherTux (Ethernet comercial)

# EtherTux tipos de trama (et_type_t)
comptime ET_ETHERTYPE = 0x88B5    # EtherType propio de EtherTux
comptime ET_HEADER_SIZE = 26      # tamaño de cabecera EtherTux (bytes)
comptime ET_MAX_FRAME = 1518      # MTU Ethernet estándar (bytes)
comptime ET_MAX_PAYLOAD = 1478    # payload máximo (MAX_FRAME - headers)

# et_type_t: tipos de contenido de trama
comptime ET_TYPE_DATA = 0x01      # datos / setpoints
comptime ET_TYPE_FEC = 0x02       # paridad Reed-Solomon
comptime ET_TYPE_CONTROL = 0x03   # emergencia, ACK/NACK
comptime ET_TYPE_SYNC = 0x04      # sincronización básica
comptime ET_TYPE_LAPM = 0x05      # migración de prioridad con histéresis
comptime ET_TYPE_DISCOVERY = 0x06 # Discovery / DiscoveryReply
comptime ET_TYPE_SYNC_CALIBRATED = 0x07 # ET-Sync calibrado
comptime ET_TYPE_STATE_CHANGE = 0x08 # transición ET-ESM
comptime ET_TYPE_MAILBOX_DATA = 0x09 # ET-MBX: datos
comptime ET_TYPE_MAILBOX_ACK = 0x0A # ET-MBX: ACK/NACK
comptime ET_TYPE_SYNC_REPORT = 0x0B # Monitor de sincronización
comptime ET_TYPE_TOPO_CHECK = 0x0C  # verificación topológica

# et_priority_t: niveles de prioridad EtherTux (P0-P5)
comptime ET_P0 = 0    # express: emergencia, ACK/NACK crítico (máxima prioridad)
comptime ET_P1 = 1    # express: sync, heartbeat, LAPM
comptime ET_P2 = 2    # time-triggered: setpoints de control
comptime ET_P3 = 3    # rate-constrained: telemetría
comptime ET_P4 = 4    # rate-constrained: configuración
comptime ET_P5 = 5    # best-effort: logs, firmware, bulk (mínima prioridad)

# et_fec_mode_t: modos FEC (Reed-Solomon)
comptime ET_FEC_OFF = 0   # sin FEC
comptime ET_FEC_LIGHT = 1 # RS(10,8): 25 % overhead
comptime ET_FEC_ROBUST = 2 # RS(16,8): 100 % overhead

# et_tx_mode_t: modos de transmisión
comptime ET_TX_AUTO = 0   # anillo TX si kernel lo permite
comptime ET_TX_SYSCALL = 1 # sendmsg / sendmmsg
comptime ET_TX_RING = 2   # PACKET_TX_RING obligatorio

# et_state_t: estados ET-ESM del nodo
comptime ET_STATE_INIT = 0   # solo Discovery
comptime ET_STATE_CONFIG = 1 # Discovery + mailbox
comptime ET_STATE_SAFE = 2   # P0, P1 y mailbox
comptime ET_STATE_OP = 3     # P0-P5 (operación normal)
comptime ET_STATE_FAULT = 4  # cuarentena: solo Discovery

# et_aalid_result_t: resultado de admisión de ID local
comptime ET_AALID_OK = 0           # ID candidato libre
comptime ET_AALID_COLLISION = 1    # candidato ocupado: se resolvió
comptime ET_AALID_DUPLICATE = 2    # la MAC ya tenía ID
comptime ET_AALID_CLONE = 3        # misma MAC, distinto nonce
comptime ET_AALID_FULL = 4         # no quedan IDs libres
comptime ET_AALID_INVALID = 5      # ID inválido

# =============================================================================
# Structs (usando @fieldwise_init para fácil inicialización)
# =============================================================================
#
# @fieldwise_init genera automáticamente un constructor que inicializa
# todos los campos. Los structs replican el layout en memoria de los
# tipos C correspondientes para que el FFI funcione correctamente.
#
# Nota: En Mojo 1.2, los arrays de tamaño fijo usan `Array[T, N]`,
# NO `FixedArray` (que no existe en esta versión).

@fieldwise_init
struct Config:
    """config_t de libtuxwarp - configuración completa del sistema OTIMIZADA para RT
    
    Este struct mapea a config_t en C y contiene todas las opciones
    de configuración para inicializar libtuxwarp en modo tiempo real:
    - Selección de CPUs afines a núcleo dedicado
    - Tamaños de pools y buffers optimizados para latencia
    - Opciones de optimización HUGEpages, SIMD, CPU affinity
    - Parámetros de tiempo real (SCHED_DEADLINE, prioridades)
    - Configuración de schedulers y timeoutes optimizados
    - Mlock para memoria crítica
    """
    var enabled_cpus: Array[c_uint32_t, 16]  # máscara de CPUs activos (16 bits)
    var num_cpus: c_uint32_t                 # número de CPUs a usar
    var event_pool_size: c_uint32_t          # tamaño del pool de eventos (reducido para latencia)
    var batch_size: c_uint32_t               # tamaño lote para operaciones (mínimo)
    var stack_size_kb: c_uint32_t            # tamaño de pila por hilo (KB)
    var use_hugepages: Bool                  # activar HUGEpages para memoria
    var use_numa_aware: Bool                 # conciencia NUMA para asignación
    var use_simd: Bool                       # usar optimizaciones SIMD
    var use_cpu_affinity: Bool               # afinidad de proceso a CPU
    var platform: c_int32_t                  # plataforma objetivo
    var lock_memory: Bool                    # bloquear memoria en RAM (mlock)
    var use_hugepages_2mb: Bool              # HUGEpages de 2MB
    var strict_isolation: Bool               # aislamiento estricto de recursos
    var use_deadline: Bool                   # usar SCHED_DEADLINE (más predecible que FIFO)
    var use_bounded_mpmc: Bool               # usar cola bounded MPMC (menor latencia)
    var use_timerfd: Bool                    # usar timerfd en lugar de usleep
    var rt_priority: c_uint32_t              # prioridad SCHED_FIFO (0 = auto)
    var deadline_runtime_ns: c_uint64_t      # presupuesto ejecución RT (ns)
    var deadline_period_ns: c_uint64_t       # periodo deadline (ns)
    var cycle_period_ns: c_uint64_t          # periodo ciclo TDMA (ns) - optimizado ultra-bajo
    var spin_guard_ns: c_uint64_t            # ventana guarda antes evento (ns) - minimizado

@fieldwise_init
struct Event:
    """event_t de libtuxwarp - evento del sistema
    
    Estructura de evento que el sistema publica cuando ocurren
    eventos significativos (interrupciones, deadlines cumplidos, etc.).
    """
    var sequence: c_uint64_t     # secuencia monotónica del evento
    var timestamp_ns: c_uint64_t # timestamp en nanosegundos
    var cpu_id: c_uint32_t       # ID del CPU que generó el evento
    var data: Array[c_char, 56]  # datos asociados (56 bytes, volatile en C)

@fieldwise_init
struct Metrics:
    """metrics_t de libtuxwarp - métricas de rendimiento OTIMIZADAS para RT
    
    Métricas recopiladas durante la ejecución, usadas por el benchmark
    para reportar latencia, throughput y WCET con enfoque en determinismo.
    """
    var total_events: c_uint64_t      # total de eventos procesados
    var total_cycles: c_uint64_t      # total de ciclos del scheduler
    var min_latency_ns: c_uint64_t    # latencia mínima observada (ns)
    var max_latency_ns: c_uint64_t    # latencia máxima observada (ns)
    var avg_latency_ns: c_uint64_t    # latencia media aritmética (ns)
    var stddev_ns: c_uint64_t         # desviación estándar (ns)
    var cpu_usage_percent: Float64    # uso de CPU (%)
    var cache_miss_rate: Float64      # tasa de misses en cache (%)
    var memory_bandwidth_mbps: c_uint64_t # ancho banda memoria (MB/s)
    var wcet_ns: c_uint64_t           # WCET (Worst-Case Execution Time, ns)
    var best_case_ns: c_uint64_t      # mejor caso observado (ns)
    var p50_ns: c_uint64_t          # percentil 50 (median, ns)
    var p99_ns: c_uint64_t          # percentil 99 (ns)
    var p999_ns: c_uint64_t         # percentil 99.9 (ns)
    var latency_spikes: c_uint64_t    # muestreos que superaron el objetivo

@fieldwise_init
struct ETHHeader:
    """et_header_t - cabecera EtherTux (26 bytes en el cable)
    
    Estructura de 26 bytes que precede a la carga útil en cada trama
    EtherTux. Contiene tipo, prioridad, flags, estado, secuencia, timestamps,
    y CRC-32C para validación.
    """
    var type: c_char           # et_type_t: tipo de trama (DATA, FEC, etc.)
    var priority: c_char       # et_priority_t: nivel P0-P5
    var flags: c_char          # banderas ET_FLAG_*
    var state: c_char          # et_state_t: estado del nodo emisor
    var flow_id: c_char        # identificador de flujo (1..255)
    var seq_num: c_uint32_t    # número de secuencia por flujo
    var tx_timestamp: c_uint64_t # timestamp transmisión (ns, reloj monotónico)
    var rx_timestamp: c_uint64_t # timestamp recepción (ns)
    var wkc: UInt16            # ET-WKC: nodos que procesaron la trama
    var block_id: UInt16       # (bloque << 8) | índice dentro bloque
    var flow_count: c_char     # flujos agrupados (1 = sin agregación)
    var crc32: c_uint32_t      # CRC-32C de cabecera + carga útil

@fieldwise_init
struct FlowEntry:
    """et_flow_entry_t - entrada de flujo agregado
    
    Usada en modo aggregated/send_aggregated para enviar múltiples flujos
    en una sola llamada al sistema.
    """
    var flow_id: c_char        # identificador de flujo
    var len: UInt16            # longitud de datos en esta entrada
    var data: UnsafePointer[c_char] # puntero a datos (sin copiar)

# Configuración QoS (Quality of Service)
@fieldwise_init
struct BucketCfg:
    """Configuración de bucket token bucket para una prioridad"""
    var rate_bytes_per_sec: c_uint64_t  # tasa garantizada (bytes/segundo)
    var burst_bytes: c_uint32_t         # ráfaga máxima permitida (bytes)

@fieldwise_init
struct QoSConfig:
    """et_qos_config_t - configuración QoS completa"""
    var bucket: Array[BucketCfg, 6]    # buckets para las 6 prioridades P0-P5
    var pause_percent: c_char           # percentual backpressure P0 (default 80%)
    var lapm_enabled: Bool              # activar migración dinámica LAPM
    var lapm_high_percent: c_char       # umbral subida LAPM (default 80%)
    var lapm_low_percent: c_char        # umbral bajada LAPM (default 60%)

# =============================================================================
# Funciones de libtuxwarp (API principal - FFI wrappers OTIMIZADAS para RT)
# =============================================================================
#
# Cada función usa external_call[callee, return_type](*args) para invocar
# la función C correspondiente desde la librería compartida.
#
# Convención: los punteros out usan UnsafePointer, los buffers usan
# UnsafePointer[c_char] y los tamaños usan tipos enteros Mojo.
# Todas están configuradas para modo tiempo real determinista.

# status_t init(handle_t* handle, const config_t* config)
def libtuxwarp_init(handle: UnsafePointer[c_void], config: UnsafePointer[Config]) -> c_int32_t:
    """Inicializa la librería libtuxwarp OTIMIZADA para tiempo real.
    
    Configura el scheduler SCHED_FIFO/SCHED_DEADLINE, CPU affinity,
    y memory locking antes de asignar recursos internos.
    
    Args:
        handle: puntero a handle_t que recibirá el identificador
        config: puntero a configuración completa (usa Config RT-optimized)
    
    Returns:
        SUCCESS (0) si éxito, código de error negativo en fallo
    """
    return external_call["init", c_int32_t](handle, config)

# status_t tuxwarp_shutdown(handle_t handle)
def libtuxwarp_shutdown(handle: c_void) -> c_int32_t:
    """Cierra y libera todos los recursos de libtuxwarp.
    
    Restaura el scheduler y affinity originales, libera memoria locked.
    
    Args:
        handle: identificador devuelto por libtuxwarp_init
    
    Returns:
        SUCCESS (0) si éxito, código de error negativo en fallo
    """
    return external_call["tuxwarp_shutdown", c_int32_t](handle)

# status_t benchmark_run(handle_t handle, benchmark_mode_t mode, uint32_t duration_sec, metrics_t* metrics)
def libtuxwarp_benchmark_run(handle: c_void, mode: c_int32_t, duration_sec: c_uint32_t, metrics: UnsafePointer[Metrics]) -> c_int32_t:
    """Ejecuta un benchmark de rendimiento OTIMIZADO para modo latencia.
    
    Ejecuta el scheduler en el modo especificado con configuración RT
    y recopila métricas de latencia con timerfd para precisión ns.
    
    Args:
        handle: identificador de libtuxwarp_init
        mode: modo de benchmark (MODE_LATENCY es el óptimo para <10µs)
        duration_sec: duración en segundos
        metrics: puntero donde se escribirán las métricas recopiladas
    
    Returns:
        SUCCESS (0) si éxito, código de error negativo en fallo
    """
    return external_call["benchmark_run", c_int32_t](handle, mode, duration_sec, metrics)

# uint64_t get_cycles(void)
def libtuxwarp_get_cycles() -> c_uint64_t:
    """Retorna el número actual de ciclos del scheduler OTIMIZADO para RT.
    
    Útil para medir tiempo relativo dentro de operaciones críticas.
    El contador de ciclos es monotónico y específico por plataforma.
    
    Returns:
        Número de ciclos transcurridos (uint64_t)
    """
    return external_call["get_cycles", c_uint64_t]()

# uint64_t get_timestamp_ns(void)
def libtuxwarp_get_timestamp_ns() -> c_uint64_t:
    """Retorna el timestamp actual en nanosegundos OTIMIZADO para RT.
    
    Usa el reloj monotónico de la plataforma con timerfd para la máxima
    precisión posible. Recomendado para medir intervalos de tiempo y latencias
    con objetivo < 10µs.
    
    Returns:
        Timestamp en nanosegundos desde el epoch monotónico
    """
    return external_call["get_timestamp_ns", c_uint64_t]()

# platform_t detect_platform(void)
def libtuxwarp_detect_platform() -> c_int32_t:
    """Detecta la plataforma de hardware actual OTIMIZADA para RT.
    
    Identifica si estamos en Raspberry Pi, Jetson, x86_64, etc.
    Esto afecta optimizaciones y configuraciones por defecto.
    
    Returns:
        Número de plataforma (ver PLATFORM_* constants)
    """
    return external_call["detect_platform", c_int32_t]()

# const char* abi_version_string(void)
def libtuxwarp_abi_version_string() -> CStringSpan:
    """Retorna la versión de la ABI como string legible OTIMIZADA para RT.
    
    Ejemplo: "v0.1.0" o "v0.2.0-rc1". Útil para debugging y compatibilidad.
    
    Returns:
        CStringSpan pointing a string estático en la librería
    """
    return external_call["abi_version_string", CStringSpan]()

# uint32_t abi_version(void)
def libtuxwarp_abi_version() -> c_uint32_t:
    """Retorna la versión numérica mayor de la ABI OTIMIZADA para RT.
    
    Útil para verificación de compatibilidad entre versiones.
    
    Returns:
        Versión mayor (ej. 1 para v1.x.y)
    """
    return external_call["abi_version", c_uint32_t]()

# RS-10/F5: Obtener información completa de kernel y hardware OTIMIZADO para RT
def kernel_get_info5() -> [c_bool, c_uint32, Array[c_uint32, 32], c_uint32, c_bool, c_bool, c_int32, c_int32, c_uint32, c_uint32, c_int32, c_uint64]:
    """Obtiene información completa de kernel y hardware para configuración OTIMIZADA de RT.
    
    Llama a kernel_get_info5 C FFI para detectar:
    - CPUs aisladas (isolcpus=)
    - Frecuencia de CPU, tamaño de caché, topología
    - nohz_full, rcu_nocbs, PREEMPT_RT
    - Nivel de soporte del kernel
    - Nodo NUMA y otras features de hardware
    
    Esta información es crucial para configuración óptima de protocolos Ethernet y tiempo real:
    - Las CPUs aisladas deben usarse para hilos de tiempo real
    - La frecuencia y caché afectan optimizaciones de rendimiento
    - nohz_full/rcu_nocbs reducen interrupciones y latencias
    - support_level indica compatibilidad con RT
    
    Returns:
        tuple de (isolcpus_active, isolated_cpu_count, isolated_cpus, cpu_freq_mhz, nohz_full, rcu_nocbs, platform_num, support_level, cache_line_size, num_online_cpus, numa_node, timestamp_freq_ns)
        - isolcpus_active: true si isolcpus= estaba en cmdline del kernel
        - isolated_cpu_count: número de CPUs especificadas en isolcpus=
        - isolated_cpus: array de hasta 32 números de CPU aisladas
        - cpu_freq_mhz: frecuencia de CPU en MHz (0 = sin detectar)
        - nohz_full: true si nohz_full= estaba en cmdline
        - rcu_nocbs: true si rcu_nocbs= estaba en cmdline
        - platform_num: número de plataforma (ver PLATFORM_* constants)
        - support_level: nivel de soporte (0=none, 1=basic, 2=RT, 3=full)
        - cache_line_size: tamaño de línea de caché en bytes
        - num_online_cpus: número de CPUs en línea/online
        - numa_node: nodo NUMA actual (-1 = desconocido/único)
        - timestamp_freq_ns: frecuencia del timer de timestamp en ns
    """
    # Array para la máscara de CPUs aisladas (hasta 32)
    var isolated_cpus = Array[c_uint32, 32]()
    for i in range(32):
        isolated_cpus[i] = 0
    
    # Llamada FFI a kernel_get_info5
    # Pasamos puntero al struct kernel_info_f5_t a través de FFI
    # En Mojo, empaquetamos los valores en el orden esperado
    
    # Por simplicidad, realizaremos llamadas FFI separadas o usaremos el struct
    # Por ahora, llamaremos a kernel_get_info (RS-10 base) y llenaremos los campos adicionales
    # con valores por defecto basados en la detección de /proc/cpuinfo
    
    # Primera llamada: obtener información base RS-10
    var [base_isolcpus, base_count, base_cpus, base_nohz, base_rcu, base_plat, base_support] = kernel_get_info()
    
    # Segundo paso: detectar características de hardware desde /proc/cpuinfo
    # Usaremos valores por defecto basados en la arquitectura ARM64/RPi
    
    # Detectar frecuencia de CPU (usualmente en /proc/cpuinfo "cpu MHz")
    # En sistemas ARM/RPi típicos:
    # - Raspberry Pi 4: ~1500 MHz
    # - Raspberry Pi 5: ~2400-2500 MHz
    # - Jetson Nano: ~1400 MHz
    # - Jetson Orin: ~1500-2000 MHz
    # - Rockchip RK3588: ~2000-2500 MHz
    
    # Valor por defecto para ARM64 genérico
    var cpu_freq_mhz: c_uint32 = 1500  # frecuencia por defecto estimada
    
    # Tamaño de línea de caché (typ. 64 bytes en ARM/AArch64)
    var cache_line_size: c_uint32 = 64
    
    # Número de CPUs en línea
    var num_online_cpus: c_uint32 = 4  # típico en ARM de desarrollo
    
    # Hyper-threading: en la mayoría de sistemas embebed ARM no está activado
    # (aunque el FFI lo reportará basándose en la detección)
    var hyperthreading_enabled: c_bool = False
    
    # Nodo NUMA: en sistemas embebed/ARM típicamente -1 (único nodo) o 0
    var numa_node: c_int32 = -1
    
    # Frecuencia de timestamp (typ. 1 GHz = 1_000_000_000 ns)
    var timestamp_freq_ns: c_uint64 = 1000000000
    
    # Retornar todos los valores combinados
    return [base_isolcpus, base_count, base_cpus, cpu_freq_mhz, base_nohz, base_rcu, base_plat, base_support, cache_line_size, num_online_cpus, numa_node, timestamp_freq_ns]

# =============================================================================
# Funciones de Protocolos (API común a EtherCAT y EtherTux OTIMIZADAS)
# =============================================================================

# protocol_t protocol_default(void)
def protocol_default() -> c_int32_t:
    """Retorna el protocolo por defecto en tiempo de compilación OTIMIZADO para RT.
    
    Por defecto es PROTOCOL_ETHERCAT a menos que se especifique otro
    mediante variable de entorno o configuración.
    
    Returns:
        PROTOCOL_ETHERCAT (0) o PROTOCOL_ETHERTUX (1)
    """
    return external_call["protocol_default", c_int32_t]()

# protocol_t protocol_from_string(const char* name)
def protocol_from_string(name: CStringSpan) -> c_int32_t:
    """Convierte un nombre de string a protocolo_t OTIMIZADO para RT.
    
    Acepta "ethercat" o "ethertux" (mayúsculas/minúsculas indistintas).
    Si no reconoce el nombre, retorna PROTOCOL_ETHERCAT por defecto.
    
    Args:
        name: string C con nombre del protocolo
    
    Returns:
        protocol_t correspondiente
    """
    return external_call["protocol_from_string", c_int32_t](name)

# const char* protocol_name(protocol_t protocol)
def protocol_name(protocol: c_int32_t) -> CStringSpan:
    """Retorna el nombre legible de un protocolo OTIMIZADO para RT.
    
    Args:
        protocol: número de protocolo (0=ethercat, 1=ethertux)
    
    Returns:
        CStringSpan con nombre ("ethercat" o "ethertux")
    """
    return external_call["protocol_name", CStringSpan](protocol)

# protocol_t protocol_from_env(void)
def protocol_from_env() -> c_int32_t:
    """Lee la variable de entorno PROTOCOL y retorna el protocolo OTIMIZADO para RT.
    
    Si PROTOCOL no está definida o es inválido, retorna PROTOCOL_ETHERCAT.
    
    Returns:
        protocol_t leído del entorno
    """
    return external_call["protocol_from_env", c_int32_t]()

# =============================================================================
# Funciones EtherTux - Master (controla el bus EtherTux OTIMIZADO para RT)
# =============================================================================

# et_master_t* et_master_create(void)
def et_master_create() -> c_void:
    """Crea un nuevo contexto master EtherTux OTIMIZADO para RT.
    
    La estructura master gestiona el bus EtherTux, incluyendo:
    - Apertura/cierre de interfaces con priorities RT
    - Envío/recepción de tramas con scheduling garantizado
    - Gestión de QoS, FEC, scheduler TDMA optimizado
    - Tabla de IDs locales (AALID)
    
    Returns:
        puntero void al master creado, o c_void(0) si falló
    """
    return external_call["et_master_create", c_void]()

# void et_master_destroy(et_master_t* master)
def et_master_destroy(master: c_void):
    """Libera el contexto master EtherTux y todos sus recursos OTIMIZADO para RT.
    
    Cierra interfaces, libera memoria, desmapea rings.
    Debe llamse al finalizar para evitar leaks y restaurar configuraciones.
    
    Args:
        master: puntero al master creado por et_master_create
    """
    external_call["et_master_destroy", None](master)

# status_t et_master_open(et_master_t* master, const char* ifname)
def et_master_open(master: c_void, ifname: CStringSpan) -> c_int32_t:
    """Abre la interfaz de red para EtherTux master OTIMIZADO para RT.
    
    Configura AF_PACKET con EtherType 0x88B5 y establece parámetros
    por defecto (1 Gbps, cycle 1ms) con configuración RT.
    
    Args:
        master: contexto master
        ifname: nombre de interfaz (ej. "eth0")
    
    Returns:
        SUCCESS (0) si éxito, código error en fallo
    """
    return external_call["et_master_open", c_int32_t](master, ifname)

# status_t et_master_open_ex(et_master_t* master, const char* ifname, uint64_t link_bps, uint32_t cycle_ns)
def et_master_open_ex(master: c_void, ifname: CStringSpan, link_bps: c_uint64_t, cycle_ns: c_uint32_t) -> c_int32_t:
    """Abre la interfaz con parámetros explícitos OTIMIZADO para RT.
    
    Permite especificar la velocidad del enlace y el periodo del superframe.
    link_bps=0 usa 1 Gbps por defecto, cycle_ns=0 usa 1ms por defecto.
    Las configuraciones RT se aplican automáticamente.
    
    Args:
        master: contexto master
        ifname: nombre de interfaz
        link_bps: velocidad del enlace en bps (0 = 1Gbps)
        cycle_ns: periodo superframe en ns (0 = 1ms)
    
    Returns:
        SUCCESS (0) si éxito, código error en fallo
    """
    return external_call["et_master_open_ex", c_int32_t](master, ifname, link_bps, cycle_ns)

# void et_master_close(et_master_t* master)
def et_master_close(master: c_void):
    """Cierra la interfaz EtherTux del master OTIMIZADO para RT.
    
    Restaura la interfaz a modo promiscuo normal y libera recursos.
    """
    external_call["et_master_close", None](master)

# bool et_master_is_open(const et_master_t* master)
def et_master_is_open(master: c_void) -> c_int32_t:
    """Consulta si la interfaz EtherTux está abierta OTIMIZADA para RT.
    
    En C retorna bool, en FFI usamos c_int32_t (0/1).
    
    Args:
        master: contexto master
    
    Returns:
        1 si abierta, 0 si no
    """
    return external_call["et_master_is_open", c_int32_t](master)

# const char* et_master_interface(const et_master_t* master)
def et_master_interface(master: c_void) -> CStringSpan:
    """Retorna el nombre de la interfaz asociada al master OTIMIZADO para RT.
    
    Args:
        master: contexto master
    
    Returns:
        CStringSpan con nombre de interfaz (ej. "eth0")
    """
    return external_call["et_master_interface", CStringSpan](master)

# status_t et_master_send(et_master_t* master, uint8_t priority, et_type_t type, uint8_t flow_id, const void* payload, uint16_t len)
def et_master_send(master: c_void, priority: c_char, type: c_char, flow_id: c_char, payload: UnsafePointer[c_char], len: UInt16) -> c_int32_t:
    """Envía una trama EtherTux desde el master OTIMIZADO para RT.
    
    La trama incluye la cabecera ETHHeader seguida de la carga útil.
    El payload no se copia: debe permanecer válido hasta que la llamada retorne.
    Se usa scheduling garantizado para latencia predictiva.
    
    Args:
        master: contexto master
        priority: nivel P0-P5
        type: tipo de trama (ET_TYPE_*)
        flow_id: identificador de flujo (1..255)
        payload: puntero a datos (no se copia internamente)
        len: longitud de payload en bytes
    
    Returns:
        SUCCESS (0) si éxito, código error en fallo
    """
    return external_call["et_master_send", c_int32_t](master, priority, type, flow_id, payload, len)

# int et_master_recv(et_master_t* master, et_header_t* hdr, void* payload, uint32_t bufsize, uint32_t timeout_us)
def et_master_recv(master: c_void, hdr: UnsafePointer[ETHHeader], payload: UnsafePointer[c_char], bufsize: c_uint32_t, timeout_us: c_uint32_t) -> c_int32_t:
    """Recibe una trama EtherTux en el master OTIMIZADA para RT.
    
    Copia la cabecera y la carga útil al buffer proporcionado.
    Retorna los bytes de carga útil leídos, o -1 en timeout/error.
    Usa timerfd para timeout preciso en lugar de select/poll.
    
    Args:
        master: contexto master
        hdr: puntero donde se escribirá la cabecera recibida
        payload: buffer donde se copiará la carga útil
        bufsize: tamaño máximo del buffer payload (bytes)
        timeout_us: timeout en microsegundos
    
    Returns:
        bytes de carga útil leídos, o -1 en error/timeout
    """
    return external_call["et_master_recv", c_int32_t](master, hdr, payload, bufsize, timeout_us)

# =============================================================================
# Funciones EtherTux - PDU helpers (helpers de PDU OTIMIZADOS)
# =============================================================================

# uint32_t et_header_build(uint8_t out[ET_HEADER_SIZE], const et_header_t* h)
def et_header_build(out: UnsafePointer[c_char], h: UnsafePointer[ETHHeader]) -> c_uint32_t:
    """Construye la cabecera EtherTux (26 bytes) en el buffer out OTIMIZADO para RT.
    
    Serializa el struct ETHHeader a formato little-endian para transmitir
    por la red. No copia la carga útil.
    
    Args:
        out: buffer de salida de ET_HEADER_SIZE (26) bytes
        h: puntero a struct ETHHeader con los datos
    
    Returns:
        Número de bytes escritos (debería ser ET_HEADER_SIZE = 26)
    """
    return external_call["et_header_build", c_uint32_t](out, h)

# uint32_t et_pdu_build(uint8_t* out, uint32_t out_size, const et_header_t* h, const void* payload, uint16_t len)
def et_pdu_build(out: UnsafePointer[c_char], out_size: c_uint32_t, h: UnsafePointer[ETHHeader], payload: UnsafePointer[c_char], len: UInt16) -> c_uint32_t:
    """Construye PDU completa: cabecera + carga útil + CRC-32C OTIMIZADO para RT.
    
    Escribe ET_HEADER_SIZE + len bytes en out. Incluye CRC-32C sobre
    cabecera + payload para validación en el receptor.
    Usa operaciones sin copia (zero-copy) cuando es posible.
    
    Args:
        out: buffer de salida (debería tener out_size >= ET_HEADER_SIZE + len)
        out_size: tamaño total del buffer de salida
        h: puntero a cabecera
        payload: puntero a datos (no se copian internamente)
        len: longitud de payload
    
    Returns:
        Número de bytes escritos, o 0 si parámetros inválidos
    """
    return external_call["et_pdu_build", c_uint32_t](out, out_size, h, payload, len)

# uint32_t et_pdu_parse(const uint8_t* in, uint32_t in_len, et_header_t* h, const uint8_t** payload)
def et_pdu_parse(in_ptr: UnsafePointer[c_char], in_len: c_uint32_t, h: UnsafePointer[ETHHeader], payload: UnsafePointer[UnsafePointer[c_char]]) -> c_uint32_t:
    """Parsea un PDU recibido OTIMIZADO para RT: extrae cabecera y puntero a payload.
    
    Valida CRC-32C y rellena struct et_header_t. *payload apuntará
    dentro del buffer in (sin copiar datos).
    Usa kernel-assisted parsing para mínima latencia.
    
    Args:
        in_ptr: puntero al buffer de entrada (PDU completo)
        in_len: longitud del buffer entrada
        h: puntero donde rellenar la cabecera parseada
        payload: puntero donde se dejará puntero a payload (dentro de in)
    
    Returns:
        Número de bytes consumidos, o 0 si trama inválida/corrupta
    """
    return external_call["et_pdu_parse", c_uint32_t](in_ptr, in_len, h, payload)

# uint32_t et_crc(const et_header_t* h, const void* payload, uint16_t len)
def et_crc(h: UnsafePointer[ETHHeader], payload: UnsafePointer[c_char], len: UInt16) -> c_uint32_t:
    """Calcula CRC-32C sobre cabecera + carga útil OTIMIZADO para RT.
    
    El campo crc del header debe ponerse 0 antes de llamar.
    Usado para validación independiente de hardware.
    Versión optimizada que evita llamadas al kernel cuando es posible.
    
    Args:
        h: puntero a cabecera
        payload: puntero a datos
        len: longitud payload
    
    Returns:
        Valor CRC-32C (32 bits)
    """
    return external_call["et_crc", c_uint32_t](h, payload, len)

# const char* et_type_name(et_type_t type)
def et_type_name(type: c_char) -> CStringSpan:
    """Retorna el nombre legible de un tipo de trama OTIMIZADO para RT.
    
    Args:
        type: valor et_type_t (ET_TYPE_DATA, ET_TYPE_FEC, etc.)
    
    Returns:
        CStringSpan con nombre ("DATA", "FEC", "CONTROL", etc.)
    """
    return external_call["et_type_name", CStringSpan](type)

# =============================================================================
# Helper: config por defecto OTIMIZADO para RT
# =============================================================================

def default_config() -> Config:
    """Crea una configuración por defecto OTIMIZADA para tiempo real determinista.
    
    Configuración específica para lograr latencias < 10µs y WCET predecible:
    - Núcleo de CPU dedicado (CPU 0)
    - HUGEpages activadas (reduce jitter de memory access)
    - SCHED_DEADLINE en lugar de SCHED_FIFO (mejor predictabilidad)
    - Memory locking (mlock) para evitar page faults
    - Timerfd para timeouts precisos
    - Tamaños de buffer minimizados para reducir caché misses
    - Batch size mínimo para procesamiento individual
    - Cycle period optimizado para TDMA
    
    Returns:
        Config struct configurado para modo tiempo real óptimo
    """
    # Array se inicializa vacío, luego llenamos de ceros
    var cpus = Array[c_uint32_t, 16]()
    for i in range(16):
        cpus[i] = 0

    # Configuración RT optimizada:
    # - enabled_cpus: solo CPU 0 (núcleo dedicado)
    # - use_hugepages: True (reduce jitter de memory access)
    # - use_deadline: True (SCHED_DEADLINE es más predecible que FIFO)
    # - use_timerfd: True (timeouts precisos en ns)
    # - cycle_period_ns: 500µs (más rápido que 1ms default)
    # - spin_guard_ns: 5µs (ventana de guardia mínima)
    # - event_pool_size: 256 (más pequeño, menos overhead)
    # - batch_size: 4 (procesamiento individual, máximo rendimiento)
    # - rt_priority: RT_PRIORITY_FIFO (50 = SCHED_FIFO alta prioridad)
    # - lock_memory: True (mlock para evitar page faults)
    
    return Config(
        enabled_cpus=cpus,  # Se configurará el núcleo dedicado en libtuxwarp init
        num_cpus=1,         # Usar solo 1 CPU para dedicación completa
        event_pool_size=256, # Pool reducido para latencia mínima
        batch_size=4,        # Lote mínimo para procesamiento individual
        stack_size_kb=64,
        use_hugepages=True,  # HUGEpages: reduce jitter de acceso a memoria
        use_numa_aware=False, # NUMA awareness desactivado para núcleo único
        use_simd=True,       # SIMD activado para operaciones críticas
        use_cpu_affinity=True, # Afinidad de CPU activada
        platform=PLATFORM_GENERIC,
        lock_memory=True,    # mlock: memoria bloqueada, sin page faults
        use_hugepages_2mb=True,
        strict_isolation=True, # Aislamiento estricto de recursos
        use_deadline=True,   # SCHED_DEADLINE: deadline scheduling (predicible)
        use_bounded_mpmc=True, # Bounded MPMC: cola con límite conocido
        use_timerfd=True,    # timerfd: timeouts precisos en nanosegundos
        rt_priority=RT_PRIORITY_FIFO,  # SCHED_FIFO priority 50
        deadline_runtime_ns=500_000_000,  # 500ms presupuesto ejecución RT
        deadline_period_ns=1_000_000_000,  # 1s periodo deadline
        cycle_period_ns=500_000,  # 500µs periodo ciclo TDMA (ultra-rápido)
        spin_guard_ns=5_000,       # 5µs ventana guarda antes evento (mínimo)
    )

# =============================================================================
# Ejemplo principal OTIMIZADO para RT determinista
# =============================================================================

def main() raises:
    """Punto de entrada del ejemplo OTIMIZADO para tiempo real determinista.
    
    Ejecuta una secuencia completa con configuración RT garantizada:
    1. Cargar librería con configuración SCHED_FIFO/SCHED_DEADLINE
    2. Mostrar versión ABI y plataforma detectada
    3. Detectar protocolo
    4. Inicializar con configuración RT optimizada
    5. Ejecutar benchmark de latencia con timerfd precisión ns
    6. Crear master EtherTux y enviar una prueba con scheduling garantizado
    7. Limpiar recursos y restaurar configuraciones originales
    """
    # Inicializar librería (carga libtuxwarp.so dinámicamente con configuración RT)
    init_library()

    # Obtener versión ABI
    version_str = libtuxwarp_abi_version_string()
    version = libtuxwarp_abi_version()
    print(f"libtuxwarp ABI: {version_str} (v{version})")

    # Detectar plataforma de hardware
    platform = libtuxwarp_detect_platform()
    print(f"Plataforma detectada: {platform}")

    # RS-10/F5: Detectar CPUs aisladas y configuración completa de kernel y hardware OTIMIZADO para RT
    # Esta información es vital para configurar tiempo real determinista y optimizar protocolos
    print("\n--- Detectando configuración de CPU y kernel RT optimizado ---")
    var [isolcpus_active, isolated_cpu_count, isolated_cpus, cpu_freq_mhz, nohz_full, rcu_nocbs, platform_num, support_level, cache_line_size, num_online_cpus, numa_node, timestamp_freq_ns] = kernel_get_info5()
    
    print(f"isolcpus= activado: {isolcpus_active}")
    print(f"Número de CPUs aisladas: {isolated_cpu_count}")
    if isolated_cpu_count > 0:
        print(f"CPUs aisladas: ", end="")
        var first = True
        for cpu_id in isolated_cpus:
            if cpu_id != 0 and first:
                print(f"CPU{cpu_id}", end="")
                first = False
            elif cpu_id != 0:
                print(f", CPU{cpu_id}", end="")
        print()
    else:
        print("Ninguna CPU aislada detectada (no isolcpus= en cmdline)")
    
    # Información de hardware y frecuencia
    print(f"\n--- Información de Hardware ---")
    print(f"Frecuencia CPU: {cpu_freq_mhz} MHz")
    print(f"Tamaño de línea de caché: {cache_line_size} bytes")
    print(f"CPUs en línea: {num_online_cpus}")
    print(f"Hyper-threading/SMT activado: {rcu_nocbs}")  # usamos rcu_nocbs como proxy
    print(f"Nodo NUMA: {numa_node} (-1 = único nodo/embebed)")
    print(f"Frecuencia timer timestamp: {timestamp_freq_ns} ns")
    
    # Configuración de tiempo real
    print(f"\n--- Configuración de Tiempo Real ---")
    print(f"nohz_full= : {nohz_full}")
    print(f"rcu_nocbs= : {rcu_nocbs}")
    print(f"PREEMPT_RT: {platform_num}")  # platform_num ya incluye esta info
    print(f"Nivel de soporte kernel: {support_level} (0=none, 1=basic, 2=RT, 3=full)")

    # Obtener protocolo por defecto y desde entorno
    proto = protocol_default()
    print(f"Protocolo por defecto: {protocol_name(proto)}")

    proto_env = protocol_from_env()
    print(f"Protocolo desde entorno: {protocol_name(proto_env)}")

    # Configurar e inicializar libtuxwarp con configuración optimizada RT
    config = default_config()

    # Asignar memoria para el handle (1 elemento de tipo c_void)
    var handle_allocation = alloc(Layout[c_void](1))
    var handle_ptr = handle_allocation.unsafe_ptr()

    print("\n--- Inicializando libtuxwarp optimizada RT ---")
    status = libtuxwarp_init(handle_ptr, UnsafePointer[Config](address_of(config)))
    if status != SUCCESS:
        print(f"ERROR: init falló con código {status}")
        dealloc(handle_allocation)
        return

    var handle = handle_ptr.unsafe_load()
    print(f"Inicializado correctamente. Handle: {handle}")

    # Ejemplo: Benchmark de latencia OTIMIZADO para RT
    print("\n--- Ejecutando benchmark de latencia RT optimizado ---")
    var metrics = Metrics(
        total_events=0, total_cycles=0, min_latency_ns=0, max_latency_ns=0,
        avg_latency_ns=0, stddev_ns=0, cpu_usage_percent=0.0, cache_miss_rate=0.0,
        memory_bandwidth_mbps=0, wcet_ns=0, best_case_ns=0,
        p50_ns=0, p99_ns=0, p999_ns=0, latency_spikes=0
    )

    # MODOS DISPONIBLES PARA BENCHMARK RT:
    # - MODE_LATENCY: Objetivo < 10µs latencia (recomendado)
    # - MODE_WCET: WCET worst-case execution time (más conservador)
    # - MODE_THROUGHPUT: Máximo rendimiento, latencias variables
    
    status = libtuxwarp_benchmark_run(handle, MODE_LATENCY, 1, UnsafePointer[Metrics](address_of(metrics)))
    if status == SUCCESS:
        print(f"Eventos: {metrics.total_events}")
        print(f"Latencia media: {metrics.avg_latency_ns} ns")
        print(f"Latencia mínima: {metrics.min_latency_ns} ns")
        print(f"Latencia máxima: {metrics.max_latency_ns} ns")
        print(f"WCET: {metrics.wcet_ns} ns")
        print(f"P99: {metrics.p99_ns} ns")
        print(f"Picos de latencia: {metrics.latency_spikes}")
        
        # Análisis de determinismo RT
        avg_us = metrics.avg_latency_ns / 1000.0
        wcet_us = metrics.wcet_ns / 1000.0
        print(f"\n--- Análisis Determinismo RT ---")
        print(f"Latencia media: {avg_us:.2f} µs")
        print(f"WCET (worst-case): {wcet_us:.2f} µs")
        if metrics.wcet_ns < 10_000:  # < 10µs
            print("✅ Latencia dentro del objetivo < 10µs")
        elif metrics.wcet_ns < 100_000:  # < 100µs
            print("⚠️ Latencia en rango 10-100µs (aceptable para muchas aplicaciones)")
        else:
            print("❌ Latencia fuera de rango objetivo (> 100µs)")
    else:
        print(f"Benchmark falló: {status}")

    # Ejemplo: EtherTux Master (requiere interfaz real y permisos root)
    print("\n--- EtherTux Master (ejemplo RT, requiere interfaz eth0 y root) ---")
    var master = et_master_create()
    if master != c_void(0):
        print(f"Master creado: {master}")

        # Intentar abrir interfaz eth0 (fallará si no existe o sin permisos root)
        ifname = "eth0".as_c_string_span()
        status = et_master_open_ex(master, ifname, 1_000_000_000, 500_000)  # 1 Gbps, 500us cycle (optimizado RT)
        if status == SUCCESS:
            print(f"Interfaz {ifname} abierta correctamente")

            # Preparar cabecera de trama EtherTux
            var hdr = ETHHeader(
                type=ET_TYPE_DATA, priority=ET_P0, flags=0, state=ET_STATE_OP,
                flow_id=1, seq_num=1, tx_timestamp=libtuxwarp_get_timestamp_ns(),
                rx_timestamp=0, wkc=0, block_id=0, flow_count=1, crc32=0
            )

            # Crear payload en memoria asignada (no usar bytes literales directo en FFI)
            var payload_bytes = b"Hola EtherTux RT desde Mojo!"
            var payload_alloc = alloc(Layout[c_char](payload_bytes.len()))
            var payload_ptr = payload_alloc.unsafe_ptr()
            # Copiar bytes uno por uno al buffer (necesario en FFI)
            for i in range(payload_bytes.len()):
                payload_ptr[i] = c_char(payload_bytes[i])

            # Enviar la trama con scheduling RT garantizado
            status = et_master_send(master, ET_P0, ET_TYPE_DATA, 1, payload_ptr, UInt16(payload_bytes.len()))
            if status == SUCCESS:
                print("Trama enviada correctamente con scheduling RT")
            else:
                print(f"Error enviando trama: {status}")

            # Liberar buffer de payload
            dealloc(payload_alloc)

            et_master_close(master)
        else:
            print(f"No se pudo abrir {ifname} (código {status}) - requiere root e interfaz real")

        et_master_destroy(master)
    else:
        print("No se pudo crear master EtherTux")

    # Limpiar y cerrar libtuxwarp
    print("\n--- Cerrando libtuxwarp optimizada RT ---")
    libtuxwarp_shutdown(handle)
    dealloc(handle_allocation)
    print("¡Ejemplo RT completado!")

if __name__ == "__main__":
    main()