# 📖 Manual de Desarrollo del Framework LibTuxWarp

## Índice del Manual

1. [Visión General del Framework](#1-visión-general-del-framework)
2. [Instalación y Configuración](#2-instalación-y-configuración)
3. [Convenciones de Código](#3-convenciones-de-código)
4. [Referencia API Central](#4-referencia-api-central)
5. [Primitivas de Concurrencia](#5-primitivas-de-concurrencia)
6. [Abstracción de Hardware](#6-abstracción-de-hardware)
7. [API de Protocolos](#7-api-de-protocolos)
8. [Gestión de Memoria](#8-gestión-de-memoria)
9. [Optimizaciones SIMD](#9-optimizaciones-simd)
10. [Manejo de Errores y Determinismo](#10-manejo-de-errores-y-determinismo)
11. [Patrones de Diseño y Mejores Prácticas](#11-patrones-de-diseño-y-mejores-prácticas)
12. [Procedimientos de Testing](#12-procedimientos-de-testing)
13. [Distribución SDK y Integración](#13-distribución-sdk-y-integración)

---

## 1. Visión General del Framework

### 1.1 Arquitectura del Sistema

El framework **libtuxwarp** está diseñado para computación en tiempo real determinista con las siguientes características clave:

- **Cero asignación dinámica en rutas críticas**: Memoria pre-asignada, *pool allocators* estáticos, *ring buffers* y colas lock-free
- **Concurrencia lock-free**: Operaciones SPSC/MPMC sin *mutex*, usando operaciones atómicas C11
- **Alineación de caché**: Estructuras alineadas a 64 bytes (`alignas(64)` / `CACHELINE`) para minimizar falso *sharing*
- **ABI C11 estable**: Contrato de compatibilidad hacia adelante/atrás, nunca romper el ABI una vez publicado
- **Autonomía total**: `libtuxwarp` es una librería independiente y autocontenida, sin dependencia de ninguna librería *core* externa

### 1.2 Módulos Principales

| Módulo | Directorio | Descripción |
|--------|-----------|-------------|
| **Core** | `src/core/` | Núcleo (`core.c`), histogramas/watchdog/tick (`rt.c`), pools (`mem.c`), observabilidad (`obs.c`), resiliencia (`resilience.c`), planificador (`sched.c`) |
| **Concurrency** | `include/concurrency/` | *Header-only*: *ring* SPSC (`ring.h`), *MPMC* bounded Vyukov (`mpmc.h`), cola acotada con heap (`bounded.h`), planificador (`tuxwarp_sched.h`), observabilidad (`obs.h`) |
| **Hardware** | `src/hardware/` | Reloj rápido TSC/CNTVCT (`fastclock.c`), afinidad IRQ/SMI (`irq.c`), energía (`power.c`) |
| **HWAccel** | `src/hwaccel/` | HAL de datapath: CRC-32C, GF(2^8), FEC Reed-Solomon, timestamping |
| **Platform** | `src/platform/` | Sonda de kernel (`kernel.c`) y de NICs (`net_probe.c`) |
| **Protocols** | `src/protocols/` | EtherCAT (`ethercat/`), EtherTux (`ethertux/`), selección (`protocol.c`) |
| **Transport** | `src/transport/` | Abstracción de transporte y adaptadores por protocolo |
| **Memory** | `include/memory/mem.h` + `src/core/mem.c` | *Pool* pre-asignado, *hugepages*, NUMA |
| **SIMD** | `src/simd/` | `simd_memcpy`, `simd_hash`, `simd_batch_*` (dispatch runtime: AVX-512/AVX2/SSE2/NEON/portable) |
| **Integration** | `src/integration/` | Puente de eventos hacia consumidores (`bridge.c`) |
| **Benchmark** | `src/benchmark/` + `tools/` | Modos de medición RT (`benchmark.c`) |

### 1.3 Filosofía de Diseño

- **Determinismo primero**: WCET (tiempo de ejecución en peor caso) documentado y medible
- **Sin *malloc*/*free* en rutas calientes**: Toda memoria pre-asignada al inicializar
- **Lock-free por diseño**: *Scalability* a múltiples núcleos sin contención
- **Observabilidad integrada**: *Tracers* y *counters* en tiempo real sin sobrecarga significativa
- **API C pura**: Compatibilidad con Mojo FFI, Python wrappers, KPLUG plugins

---

## 2. Instalación y Configuración

### 2.1 Requisitos Previos

| Componente | Versión Mínima | Notas |
|------------|----------------|-------|
| **GCC** | 9.0+ | `-std=c11 -O3 -march=native` |
| **CMake** | 3.16+ | Para construcción y SDK |
| **Python** | 3.8+ | Para wrappers y testing |
| **MAX** | 26.7+ | Runtime de Mojo (opcional) |
| **Linux** | 5.15+ | *hugepages*, *timerfd*, *perf* |

### 2.2 Compilación y Build

```bash
# Desde la raíz del proyecto
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
      -DUSE_SIMD=ON \
      -DBUILD_TESTS=OFF \
      -DBUILD_BENCHMARK=OFF
cmake --build build --parallel "$(nproc)"
```

Opciones de CMake reales (por defecto todas `ON` salvo `ENABLE_NATIVE`):
`BUILD_TESTS`, `BUILD_BENCHMARK`, `BUILD_TOOLS`, `BUILD_PROTOCOLS`, `USE_SIMD`,
`USE_HUGEPAGES`, `ENABLE_LTO`, `ENABLE_NATIVE` (OFF).

Alternativamente, `scripts/build.sh` resuelve flags por SBC y compilación cruzada:

```bash
./scripts/build.sh --list                  # perfiles de SBC disponibles
./scripts/build.sh --detect --release      # compilar para la SBC actual
./scripts/build.sh --sbc x86-64 --native   # compilación nativa x86-64
```

### 2.3 SDK Generation (Post-compilation)

Después de compilar `libtuxwarp.so` (o directamente con el objetivo de
instalación de CMake):

```bash
# Instalar en la raíz de la SDK (cabeceras + .so + cmake)
cmake --install build --prefix sdk

# Verificar estructura
ls sdk/lib/
ls sdk/include/libtuxwarp/
cat sdk/README.md
```

> El árbol `sdk/` es un artefacto **generado** tras compilar `libtuxwarp.so`. Su
> contenido declarativo (cabeceras `include/`, módulos CMake `share/cmake/`,
> `package.json` y `README.md`) se **versiona** en git; los binarios de `sdk/lib/`
> se regeneran con la compilación: ver §13.1.

### 2.4 Configuración de Runtime

La librería **no** usa ficheros de configuración. El comportamiento se fija con la
estructura `config_t` que recibe `init()` (definida en `libtuxwarp.h`) y con dos
variables de entorno leídas en puntos concretos:

| Variable de entorno | Valores | Efecto | Origen |
|---------------------|---------|--------|--------|
| `PROTOCOL` | `ethercat` \| `ethertux` | Protocolo de red por defecto | `src/protocols/protocol.c` |
| `TUXWARP_ET_TX_RING` | cualquier valor | Fuerza el anillo TX (`PACKET_TX_RING`) en EtherTux | `src/transport/transport_ethertux.c` |

Campos destacados de `config_t` (todos con valor por defecto seguro):

| Campo | Tipo | Descripción |
|-------|------|-------------|
| `enabled_cpus[]` / `num_cpus` | `uint32_t` | CPUs de los hilos de tick. `num_cpus == 0` (defecto) no crea hilos (runtime *pull*) |
| `event_pool_size` / `batch_size` | `uint32_t` | Tamaño del pool y de los lotes |
| `use_hugepages` / `use_hugepages_2mb` | `bool` | *Hugepages* en el pool |
| `lock_memory` | `bool` | `mlockall` + *prefault* (RT-3) |
| `use_numa_aware` | `bool` | Asignación NUMA-local (PF-5) |
| `use_simd` | `bool` | Habilita rutas SIMD |
| `use_cpu_affinity` | `bool` | Afinidad automática de hilos |
| `strict_isolation` | `bool` | Exigir `isolcpus`/`nohz_full`/`rcu_nocbs` (RT-4) |
| `use_deadline` | `bool` | `SCHED_DEADLINE` para hilos RT (RT-1) |
| `use_bounded_mpmc` | `bool` | Cola *bounded* Vyukov en lugar de la variante por defecto (PF-3) |
| `use_timerfd` | `bool` | Worker con `timerfd` en lugar de `usleep` (RT-8) |
| `rt_priority` | `uint32_t` | Prioridad `SCHED_FIFO` (`0` = auto) |
| `deadline_runtime_ns` / `deadline_period_ns` | `uint64_t` | Presupuesto y periodo de `SCHED_DEADLINE` |
| `cycle_period_ns` / `spin_guard_ns` | `uint64_t` | Superframe TDMA y ventana de guarda (*eventcount*) |
| `platform` | `platform_t` | Plataforma objetivo (afinado) |

### 2.5 Integración con Mojo

Los *bindings* de Mojo no usan un header C especial: se declaran las firmas
`API` directamente contra la librería compartida. En el repositorio hay ejemplos
listos en `examples/mojo/` (p. ej. `framework/framework_core.mojo`,
`framework/ethercat_wrapper.mojo`, `framework/ethertux_wrapper.mojo`).

```mojo
# Declaración FFI mínima contra libtuxwarp.so (esquema de examples/mojo/)
from std.ffi import external_call, OwnedDLHandle

var lib = OwnedDLHandle("libtuxwarp.so.0")
# Símbolos C exportados con visibilidad por defecto (macro API):
#   init, tuxwarp_shutdown, event_publish, event_subscribe,
#   bridge_attach, bridge_pump, hist_record, watchdog_kick, ...
```

---

## 3. Convenciones de Código

### 3.1 Estilo General

- **Indentación**: 4 espacios (no *tabs*)
- **Longitud de línea**: Máximo 120 caracteres
- **Nombres de tipo**: `snake_case` para tipos y variables, `PascalCase` para structs públicos
- **Nombres de funciones**: `snake_case`, prefijo `api_` para funciones públicas, `static inline` para funciones internas críticas

### 3.2 Directivas del Compilador

```c
/* Siempre usar estos flags en rutas críticas */
-O3 -march=native -Wall -Wextra -Werror -Wpedantic -Wconversion

/* Para determinismo */
-fno-ipa-cp-hoisting
-fno-tree-vectorize  /* re-habilitar solo si comprobado WCET */

/* Alineación crítica */
#define CACHELINE 64
#define AlignCacheLine(type) _Alignas(CACHELINE) type
```

### 3.3 Commenting y Documentación

- **Docblocks** estilo Doxygen para todas las API públicas
- **Precondiciones** y **postcondiciones** en comentarios críticos
- **WCET notes** en funciones de tiempo crítico
- **Ejemplos** en docblocks cuando la lógica no es autoexplicativa

```c
/*!
 * \brief Registra una latencia en el histograma
 * \param h Puntero al histograma
 * \param latency_ns Latencia en nanosegundos (máximo 2^63-1)
 * \return Void
 * \note WCET: O(1) division-free mediante recíproco multiplicativo
 * \attention No thread-safe: sincronización externa requerida
 */
API void hist_record(hist_t* h, uint64_t latency_ns);
```

### 3.4 Manejo de Errores

El código de error único de la librería es el enumerado `status_t` declarado en
`libtuxwarp.h` (no se usan `#define` por separado):

```c
typedef enum {
    SUCCESS = 0,
    ERROR_INIT = -1,          /* fallo de inicialización          */
    ERROR_MEMORY = -2,        /* fallo de reserva de memoria      */
    ERROR_CPU = -3,           /* afinidad / CPU no disponible     */
    ERROR_TIMEOUT = -4,       /* tiempo de espera excedido        */
    ERROR_INVALID = -5,       /* parámetro inválido (incluye NULL)*/
    ERROR_NO_HARDWARE = -6,   /* hardware ausente                 */
    ERROR_NOTSUP = -7,        /* operación no soportada           */
    ERROR_STATE = -8,         /* estado inválido para la operación*/
    ERROR_IO = -9,            /* error de E/S                     */
    ERROR_CORRUPT = -10,      /* corrupción de integridad (CRC/ECC)*/
    ERROR_FULL = -11,         /* recurso lleno (cola/ring)        */
    ERROR_BACKPRESSURE = -12, /* el productor debe reducir la tasa*/
    ERROR_DROPPED = -13,      /* descartada (best-effort)         */
    ERROR_NOTFOUND = -14      /* nodo/flujo/canal no registrado   */
} status_t;
```

Consulta obligatoria de retorno:

```c
if (unlikely(!ptr)) {
    return ERROR_INVALID;
}
```

### 3.5 Uso de Tipos Fijos

```c
/* Correcto */
uint32_t count;
int64_t timeout_ns;
size_t buffer_size;

/* Evitar */
int count;           /* ancho variable */
long timeout_ns;     /* dependiente de plataforma */
```

### 3.6 Guardias de Inclusión y Visibilidad

```c
/* abi.h - visibilidad por defecto oculta */
#define API __attribute__((visibility("default")))

/* Solo exportar lo necesario en la SDK */
```

---

## 4. Referencia API Central

### 4.1 Tipo `status_t`

Definido en `libtuxwarp.h`. Es el **único** enumerado de códigos de error (ver
§3.4 para el listado completo). Rango `0 … -14`:

```c
typedef enum {
    SUCCESS = 0,
    ERROR_INIT = -1,
    ERROR_MEMORY = -2,
    ERROR_CPU = -3,
    ERROR_TIMEOUT = -4,
    ERROR_INVALID = -5,
    ERROR_NO_HARDWARE = -6,
    ERROR_NOTSUP = -7,
    ERROR_STATE = -8,
    ERROR_IO = -9,
    ERROR_CORRUPT = -10,
    ERROR_FULL = -11,
    ERROR_BACKPRESSURE = -12,
    ERROR_DROPPED = -13,
    ERROR_NOTFOUND = -14
} status_t;
```

### 4.2 Manejadores y Tipos Opaques

```c
/* handle_t - handle de una instancia de libtuxwarp (PM-2) */
typedef void* handle_t;

/* event_t - evento publicado/consumido; alineado a línea de caché (64 B) */
typedef struct CACHE_ALIGNED {
    volatile uint64_t sequence;      /* orden global monótono        */
    volatile uint64_t timestamp_ns;  /* sello de tiempo (fastclock)  */
    volatile uint32_t cpu_id;        /* CPU que produjo el evento    */
    volatile uint8_t  data[56];      /* carga útil inline (56 B)     */
} event_t;

/* bridge_t - puente entre libtuxwarp y un consumidor (tuxrt.h) */
typedef int (*event_sink_fn)(const event_t* event, void* user);

typedef struct {
    handle_t      handle;
    event_sink_fn sink;
    void*         user;
    counters_t    counters;
    trace_t       trace;
    _Atomic bool  attached;
} bridge_t;
```

> Nota: las estructuras "manejador" (pool, ring, cola) son **opacas** y se
> definen en sus propios headers. `handle_t` es genérico (`void*`).

### 4.3 Constantes Versión

Definidas en `api/abi.h`:

```c
#define VERSION_MAJOR 0
#define VERSION_MINOR 1
#define VERSION_PATCH 0
#define VERSION_STRING "0.1.0"

/* ABI numérico (major<<16 | minor<<8 | patch) para verificación en runtime */
#define ABI_VERSION 0x000100UL
```

Verificación en runtime (funciones `abi_version()` / `abi_version_string()`):

```c
if (abi_version() != ABI_VERSION) {
    return ERROR_INIT;
}
```

### 4.4 Funciones API Principales

| Función | Descripción |
|---------|-------------|
| `status_t bridge_attach(bridge_t* bridge, handle_t handle, event_sink_fn sink, void* user)` | Conectar handle con sink |
| `status_t bridge_detach(bridge_t* bridge)` | Desconectar bridge |
| `uint64_t bridge_pump(bridge_t* bridge, uint32_t max_events, uint32_t timeout_us)` | Drenar eventos |
| `const counters_t* bridge_counters(const bridge_t* bridge)` | Obtener contadores |
| `const char* tuxwarp_namespace_info(void)` | Info del espacio de nombres propio de `libtuxwarp` |
| `status_t watchdog_init(watchdog_t* wd, uint64_t timeout_ns)` | Inicializar *watchdog* software |
| `void watchdog_kick(watchdog_t* wd)` | *Kick* del *watchdog* |
| `bool watchdog_expired(const watchdog_t* wd)` | Verificar timeout |
| `bool watchdog_hw_available(void)` | ¿Existe `/dev/watchdog` accesible? (no lo abre) |
| `status_t watchdog_hw_open(watchdog_hw_t* wd, uint64_t timeout_ns)` | Abrir y **armar** el watchdog de hardware |
| `status_t watchdog_hw_pet(watchdog_hw_t* wd)` | Alimentar el watchdog de hardware (1 byte) |
| `status_t watchdog_hw_close(watchdog_hw_t* wd, bool disarm)` | Cerrar; `disarm=true` intenta *magic close* (`'V'`) |
| `status_t tick_init(tick_t* tick, uint64_t period_ns)` | Inicializar *tick* |
| `int tick_wait(tick_t* tick)` | Bloquear hasta siguiente *tick* |
| `void tick_destroy(tick_t* tick)` | Destruir *tick* |
| `status_t mem_pool_init(mem_pool_t* pool, uint32_t pool_size, uint32_t block_size)` | Inicializar *pool* estático |
| `mem_pool_t* mem_pool_create(uint32_t pool_size, uint32_t block_size)` | Crear *pool* en heap |
| `void mem_pool_delete(mem_pool_t* pool)` | Destruir *pool* |
| `void* mem_pool_alloc(mem_pool_t* pool)` | Asignar bloque |
| `void mem_pool_free(mem_pool_t* pool, void* block)` | Liberar bloque |
| `void hist_init(hist_t* h, uint64_t bucket_ns)` | Inicializar histograma |
| `void hist_record(hist_t* h, uint64_t latency_ns)` | Registrar latencia |
| `uint64_t hist_percentile_ns(hist_t* h, double p)` | Percentil (`p50`/`p99`/`p99.9`/`p99.99`) |
| `uint64_t hist_wcet_ns(const hist_t* h)` | Obtener WCET (máximo) |
| `uint64_t hist_best_ns(const hist_t* h)` | Obtener mejor caso (mínimo) |
| `status_t bounded_init(bounded_queue_t* q, uint64_t capacity)` | Inicializar cola acotada |
| `bool bounded_push(bounded_queue_t* q, void* data)` | Empujar elemento |
| `bool bounded_pop(bounded_queue_t* q, void** out)` | Extraer elemento |
| `status_t trace_init(trace_t* t)` | Inicializar tracer |
| `int trace_mark(trace_t* t, const char* msg)` | Escribir marca |
| `void trace_destroy(trace_t* t)` | Destruir tracer |

---

## 5. Primitivas de Concurrencia

### 5.1 Ring SPSC (Single Producer - Single Consumer)

```c
typedef struct ring {
    _Alignas(CACHELINE) _Atomic uint32_t head;   /* solo productor */
    _Alignas(CACHELINE) _Atomic uint32_t tail;   /* solo consumidor */
    _Alignas(CACHELINE) void* buffer[RING_CAPACITY];  /* 4096 entries */
} ring_t;

#define RING_CAPACITY 4096
#define RING_MASK (RING_CAPACITY - 1)

/* Inicialización (header-only): pone head=tail=0 y limpia el buffer */
void ring_init(ring_t* ring);

/* Operaciones elementales */
bool ring_push(ring_t* ring, void* item);          /* devuelve false si lleno */
void* ring_pop(ring_t* ring);                      /* devuelve NULL si vacío */

/* Operaciones por lotes (I+D+i de throughput) */
uint32_t ring_push_batch(ring_t* ring, void* const* items, uint32_t n);
uint32_t ring_pop_batch(ring_t* ring, void** out, uint32_t max);

uint32_t ring_count(ring_t* ring);                 /* aproximado */
bool ring_is_empty(ring_t* ring);                  /* check vacío */
bool ring_is_full(ring_t* ring);                   /* check lleno */

/* Caso de uso: Interrupciones a proceso, logging de baja latencia
 * WCET: O(1) sin bloqueos, ~50-100 ns por operación elemental
 * Patrón: Productor escribe `head`, lee `tail`; Consumidor escribe `tail`, lee `head`
 * Sin RMW atómico en línea compartida = escalado a decenas de M ops/s
 * Batch: un único store-release por lote => menos fences y menos rebote de línea
 * Implementado como `static inline` en include/concurrency/ring.h
 */
```

### 5.2 MPMC Bounded Queue (D. Vyukov Algorithm)

```c
typedef struct bounded_cell {
    _Atomic uint64_t sequence;  /* secuencia monótona */
    void* data;
} bounded_cell_t;

typedef struct bounded_queue {
    _Alignas(CACHELINE) _Atomic uint64_t enqueue_pos;
    _Alignas(CACHELINE) _Atomic uint64_t dequeue_pos;
    bounded_cell_t* cells;       /* array pre-asignado */
    uint64_t capacity;           /* potencia de 2 */
    uint64_t mask;               /* capacity - 1 */
    void* raw;                   /* buffer alineado para free */
} bounded_queue_t;

/* Ciclo de vida (bounded.h es header-only; reserva con posix_memalign) */
status_t bounded_init(bounded_queue_t* q, uint64_t capacity);  /* redondea a pw2 */
void bounded_destroy(bounded_queue_t* q);                      /* free(q->raw) */

/* Operaciones lock-free */
bool bounded_push(bounded_queue_t* q, void* data);          /* false si lleno */
bool bounded_pop(bounded_queue_t* q, void** out);          /* false si vacío */
uint64_t bounded_count(const bounded_queue_t* q);          /* elementos en vuelo */
bool bounded_empty(const bounded_queue_t* q);              /* check vacío */
uint64_t bounded_capacity(const bounded_queue_t* q);       /* capacidad total */

/* Caso de uso: 2+ productores + 2+ consumidores
 * Sin asignación dinámica POR OPERACIÓN (las celdas se reservan UNA vez en
 * `bounded_init` con posix_memalign y se liberan en `bounded_destroy`).
 * Sin problema ABA (secuencias monótonas + acquire/release).
 * Camino caliente: sin bloqueos, sin reserva de memoria.
 * WCET: O(1) con CAS ocasional bajo contención ligera.
 */
```

### 5.3 MPMC Queue (acotada, pre-asignada — D. Vyukov)

```c
/* mpmc.h — I+D+i: se sustituye la variante Michael-Scott (que hacía
 * malloc/free por operación) por una cola acotada con almacenamiento
 * EMBEBIDO en el propio objeto. Cero asignación dinámica en runtime. */

#define MPMC_CAPACITY 1024u          /* potencia de dos, embebida */
#define MPMC_MASK (MPMC_CAPACITY - 1u)

typedef struct {
    _Alignas(64) _Atomic uint64_t sequence;  /* secuencia por celda */
    void* data;
} mpmc_cell_t;

typedef struct mpmc_queue {
    _Alignas(64) _Atomic uint64_t enqueue_pos;         /* solo productores */
    _Alignas(64) _Atomic uint64_t dequeue_pos;         /* solo consumidores */
    _Alignas(64) mpmc_cell_t cells[MPMC_CAPACITY];     /* buffer embebido */
} mpmc_queue_t;

/* Ciclo de vida (fase de arranque/parada únicamente; O(MPMC_CAPACITY)) */
void mpmc_init(mpmc_queue_t* queue);      /* deja la cola vacía */
void mpmc_destroy(mpmc_queue_t* queue);   /* reinicia estado; no libera heap */

/* Operaciones lock-free */
bool mpmc_push(mpmc_queue_t* queue, void* data);  /* false si llena */
void* mpmc_pop(mpmc_queue_t* queue);              /* NULL si vacía */
uint64_t mpmc_count(mpmc_queue_t* queue);         /* elementos en vuelo */
uint64_t mpmc_capacity(void);                     /* capacidad total */

/* Notas de diseño:
 *  - SIN malloc/free: las celdas viven dentro de `mpmc_queue_t`.
 *  - SIN ABA: índices monótonos + `sequence` por celda (acquire/release).
 *  - `enqueue_pos` y `dequeue_pos` en líneas de caché distintas.
 *  - WCET: push/pop O(1) con CAS amortizado; bucle de reintento lock-free
 *    (no acotado bajo contención extrema). Dimensionar la capacidad para
 *    mantener baja la ocupación.
 */
```


### 5.4 Observabilidad (OB Framework)

```c
/* counters_t - contadores atómicos en vivo */
typedef struct {
    _Atomic uint64_t published;
    _Atomic uint64_t consumed;
    _Atomic uint64_t dropped;
    _Atomic uint64_t errors;
    _Atomic uint64_t forwarded;
} counters_t;

/* Funciones de gestión */
void counters_init(counters_t* c);
void counters_add(counters_t* c, _Atomic uint64_t* field, uint64_t delta);
void counters_reset(counters_t* c);
void counters_print(const counters_t* c, const char* label);

/* lockfree_stats_t - estadísticas de colas libres */
typedef struct {
    uint64_t produced;
    uint64_t consumed;
    uint64_t duplicates;   /* elementos recibidos más de una vez */
    uint64_t lost;         /* elementos nunca recibidos */
} lockfree_stats_t;

/* Selftests autogenerados */
status_t selftest_bounded_queue(uint32_t producers, uint32_t consumers, uint64_t total, lockfree_stats_t* out);
status_t selftest_ring(uint64_t total, lockfree_stats_t* out);

/* trace_t - marcas ftrace/user_events */
typedef struct {
    int fd;
    bool active;
} trace_t;

status_t trace_init(trace_t* t);
int trace_mark(trace_t* t, const char* msg);
void trace_destroy(trace_t* t);
```

### 5.5 Tuxwarp Scheduler (`concurrency/tuxwarp_sched.h`)

El módulo NO expone un `sched_step()` ni un objeto planificador: son funciones
que actúan **sobre el hilo llamante** (aplican política y afinidad) más una sonda
de aislamiento de CPU. Todo se resuelve con el kernel de Linux.

```c
#include "libtuxwarp/libtuxwarp.h"   /* vía umbrella; trae <sched.h>/<pthread.h> */

/* ---- RT-1: política de tiempo real con presupuesto de admisión ---- */

typedef struct {
    uint64_t runtime_ns;   /* presupuesto de ejecución por periodo */
    uint64_t deadline_ns;  /* deadline relativo al periodo         */
    uint64_t period_ns;    /* periodo                              */
    int      cpu;          /* -1 = sin fijación de afinidad        */
} deadline_attr_t;

bool     sched_deadline_supported(void);                        /* ¿SCHED_DEADLINE? */
status_t sched_set_deadline_current(const deadline_attr_t* attr); /* aplica al hilo actual */
status_t sched_set_fifo_current(int priority);                  /* SCHED_FIFO [1..99] */
status_t sched_set_affinity_current(int cpu);                   /* fija afinidad del hilo */

/* ---- RT-4: aislamiento de CPU verificado (isolcpus/nohz_full/rcu_nocbs) ---- */

typedef struct {
    bool     isolcpus;
    bool     nohz_full;
    bool     rcu_nocbs;
    uint32_t num_isolated;
    int      isolated[MAX_CPUS];
    bool     strict_ok;    /* los tres tokens presentes y con CPUs válidas */
} isolation_t;

status_t sched_isolation_probe(isolation_t* out);         /* lee /proc/cmdline */
bool     sched_cpu_is_isolated(const isolation_t* iso, int cpu);
void     sched_isolation_print(const isolation_t* iso);
int      sched_online_cpus(void);
```

---

## 6. Abstracción de Hardware

### 6.1 Hardware Accelerators (`hardware/hwaccel.h`)

HAL que detecta en runtime las capacidades de la plataforma y selecciona la mejor
implementación verificada (nunca activa un backend sin reproducir bit a bit la
referencia software).

```c
/* Arranque y capacidades */
status_t             hwaccel_init(void);          /* construir estado (en arranque) */
uint32_t             hwaccel_selftest(void);
const hw_caps_t*     hw_caps(void);
status_t             hw_caps_for_interface(const char* ifname, hw_caps_t* out);
int                  net_probe(const char* ifname, net_caps_t* out); /* en net_probe.c */

/* CRC-32C (Castagnoli, polinomio reflejado 0x82F63B78) */
uint32_t crc32c(const void* data, size_t len);
uint32_t crc32c_raw(uint32_t seed, const void* data, size_t len);
uint32_t crc32c_sw(const void* data, size_t len);
uint32_t crc32c_sw_raw(uint32_t seed, const void* data, size_t len);
uint32_t crc32c_sw16_raw(uint32_t seed, const void* data, size_t len);
const char* crc32c_active_backend(void);   /* "sse4.2-x4" | "armv8-crc" | "sw16" | ... */
uint32_t    crc32c_selftest(const char** first_failing);
status_t    crc32c_force_backend(const char* name);

/* Álgebra de GF(2^8) — polinomio 0x11D, generador 2 */
uint8_t gf8_mul(uint8_t a, uint8_t b);
uint8_t gf8_inv(uint8_t a);

/* FEC Reed-Solomon sistemático RS(N,K) sobre GF(2^8) */
status_t rs_encode(uint8_t k, uint8_t n, const uint8_t* const* data,
                   uint8_t* const* parity, uint32_t len);
status_t rs_decode(uint8_t k, uint8_t n, uint8_t* const* blocks,
                   const bool* present, uint32_t len);

/* Timestamping: dos garantías distintas */
uint64_t tx_timestamp_ns(void);                                    /* MONOTÓNICO, no bloquea */
status_t tx_hw_timestamp_ns(const char* ifname, uint64_t* out);    /* PHC; sin PHC => ERROR_NOTSUP */
bool     hwaccel_has_hw_timestamp(const char* ifname);

/* `hw_caps_t` expone: crc32c_hw/crc32c_backend, fec_simd/fec_backend,
 * armv8_crypto, phc, launch_time, cpu_vendor/cpu_brand/cpu_family/model/stepping,
 * isa_* (sse42,pclmul,avx,avx2,avx512f/vl/bw/dq,vpclmul,gfni,vaes,sha,aes,bmi2,adx),
 * is_usb_bus, is_native_pcie, phc_clock_id, has_ptp_multicast, max_mtu. */
```

### 6.2 Kernel Abstraction (`hardware/kernel.h`)

```c
#define KERNEL_MIN_MAJOR       5   /* Linux 5.15+ soportado        */
#define KERNEL_PREFERRED_MAJOR 7   /* Linux 7.x soportado plenamente */

typedef struct {
    uint32_t major, minor, patch;
    char     release[128];      /* uname -r */
    bool     preempt_rt;        /* CONFIG_PREEMPT_RT */
    bool     isolcpus;          /* token en /proc/cmdline */
    bool     nohz_full;
    bool     rcu_nocbs;
    bool     cmdline_cached;
    bool     eevdf;             /* >= 6.6  */
    bool     sched_ext;         /* >= 6.12 */
    bool     io_uring;          /* >= 5.1  */
    bool     af_xdp;            /* >= 4.18 */
    bool     sched_deadline;    /* >= 3.14 */
    bool     sched_ext_enabled; /* disponible en runtime */
    bool     memfd_secret;      /* >= 5.14 */
    uint32_t support_level;     /* 0=none,1=básico,2=RT,3=kernel 7.x */
    cpu_set_t isolated_cpus;
    uint32_t  isolated_cpu_count;
} kernel_info_t;

status_t kernel_probe(kernel_info_t* info);
void     kernel_print(const kernel_info_t* info);
int      kernel_summary(const kernel_info_t* info, char* buf, size_t len);
bool     kernel_is_supported(const kernel_info_t* info);
```

Variante segura para FFI (en `api/kernel_info.h`), con `kernel_info_f5_t`:

```c
status_t kernel_get_info5(kernel_info_f5_t* info);   /* incluye frecuencia, caché, NUMA, nohz_full, ... */
```

### 6.3 Interrupciones y jitter (`hardware/irq.h`)

No existe un `irq_request()` de espacio de usuario. La API gestiona **afinidad** de
IRQs (para sacarlas de las CPUs aisladas) y detecta fuentes de jitter.

```c
/* Afinidad de IRQ */
typedef struct { int irq; char name[64]; cpu_set_t affinity; uint64_t count; } irq_info_t;
typedef struct { irq_info_t* irqs; uint32_t count; uint32_t capacity; } irq_table_t;

status_t  irq_table_init(irq_table_t* table);          /* lee /proc/interrupts */
void      irq_table_destroy(irq_table_t* table);
uint32_t  irq_move_away_from_isolated(const irq_table_t* table, const cpu_set_t* isolated);
status_t  irq_set_affinity(int irq, const cpu_set_t* target_affinity);
status_t  irq_get_affinity(int irq, cpu_set_t* out_affinity);
void      irq_table_print(const irq_table_t* table);

/* Detección de SMI (System Management Interrupt) */
typedef struct {
    uint64_t smi_count;
    uint64_t smi_count_delta;
    bool     msr_available;
    bool     acpi_available;
} smi_info_t;

status_t smi_init(smi_info_t* info);
status_t smi_read(smi_info_t* info);
void     smi_print(const smi_info_t* info);

/* Monitor (aproximado) de refresh DRAM */
typedef struct { uint64_t estimated_period_ns; uint64_t last_refresh_estimate_ns; } dram_refresh_monitor_t;
void dram_refresh_monitor_init(dram_refresh_monitor_t* m);
bool dram_refresh_monitor_check(const dram_refresh_monitor_t* m, uint64_t timestamp_ns);
```

### 6.4 Gestión de Energía y seguridad RT (`hardware/power.h`)

El objetivo es bloquear C-states profundos y fijar el governor, no un modelo de
estados ACPI.

```c
/* Handle RAII para el bloqueo de latencia DMA (/dev/cpu_dma_latency) */
typedef struct power_dma_latency_handle {
    int      fd;
    uint32_t previous_ns;
} power_dma_latency_handle_t;

status_t      power_dma_latency_lock(power_dma_latency_handle_t* handle); /* escribe 0 */
void          power_dma_latency_unlock(power_dma_latency_handle_t* handle);
uint32_t      power_dma_latency_current_ns(void);

status_t      power_set_governor(const char* governor);  /* "performance" | "powersave" | "schedutil" */
const char*   power_get_governor(void);
status_t      power_disable_turbo(void);

/* Seguridad de benchmarks RT */
bool          power_rt_throttling_active(void);          /* sched_rt_runtime_us > 0 */
uint32_t      power_max_safe_rt_threads(uint32_t total_cpus, uint32_t isolated_count);
```

### 6.5 Reloj rápido (`hardware/fastclock.h`)

Reloj monotónico de alta resolución (~10-15 ns/lectura en x86-64) sobre el
contador de ciclos de la CPU, calibrado una sola vez contra `CLOCK_MONOTONIC`.

```c
status_t fastclock_init(void);        /* idempotente; en arranque, nunca en camino RT */
bool     fastclock_available(void);   /* true si TSC/CNTVCT está activo */
uint64_t fastclock_now_ns(void);      /* lectura rápida, sin syscalls ni bloqueo */
uint64_t fastclock_hz(void);          /* frecuencia de la fuente (0 si fallback) */
```

`get_timestamp_ns()` (core) delega en `fastclock_now_ns()`. El bucle de
calibración está acotado a 4 ventanas de 100 ms y solo se ejecuta en la primera
inicialización.

---

## 7. API de Protocolos

### 7.1 EtherCAT (`protocols/ethercat.h`)

EtherCAT usa el EtherType `0x88A4` (constante `EC_ETHERTYPE`) sobre `AF_PACKET`.
El maestro es un tipo opaco creado con `ec_master_create()`.

```c
typedef struct ec_master ec_master_t;

/* Ciclo de vida del maestro */
ec_master_t* ec_master_create(void);
status_t ec_master_open(ec_master_t* master, const char* ifname);
status_t ec_master_open_redundant(ec_master_t* master,
                                  const char* ifname, const char* redundant_ifname);
void     ec_master_close(ec_master_t* master);
void     ec_master_destroy(ec_master_t* master);
bool     ec_master_is_open(const ec_master_t* master);
const char* ec_master_interface(const ec_master_t* master);
void     ec_master_set_timeout(ec_master_t* master, uint32_t timeout_us);

/* Escaneo y configuración del bus (devuelven nº de esclavas o -1) */
int      ec_master_scan(ec_master_t* master);
int      ec_master_config_init(ec_master_t* master);   /* estación, SII/EEPROM, buzón */
int      ec_master_config_map(ec_master_t* master);    /* SM/FMMU + direcciones lógicas */

uint32_t ec_master_slave_count(const ec_master_t* master);
const ec_slave_t* ec_master_slave(const ec_master_t* master, uint32_t index);
const uint8_t* ec_master_iomap(const ec_master_t* master);
uint32_t ec_master_iomap_size(const ec_master_t* master);

/* Acceso a registros ESC (adp = auto-incremento o dirección; ado = offset) */
int ec_master_read_reg(ec_master_t* m, uint16_t adp, uint16_t ado, void* out, uint16_t len);
int ec_master_write_reg(ec_master_t* m, uint16_t adp, uint16_t ado, const void* in, uint16_t len);
int ec_master_fp_read(ec_master_t* m, uint16_t adp, uint16_t ado, void* out, uint16_t len);
int ec_master_fp_write(ec_master_t* m, uint16_t adp, uint16_t ado, const void* in, uint16_t len);
int ec_master_broadcast_read(ec_master_t* m, uint16_t ado, void* out, uint16_t len);
int ec_master_broadcast_write(ec_master_t* m, uint16_t ado, const void* in, uint16_t len);
int ec_master_lrw(ec_master_t* m, uint32_t logical_addr, void* buf, uint16_t len);
int ec_master_lrd(ec_master_t* m, uint32_t logical_addr, void* out, uint16_t len);
int ec_master_lwr(ec_master_t* m, uint32_t logical_addr, const void* in, uint16_t len);
int ec_master_armw(ec_master_t* m, uint16_t adp, uint16_t ado, void* buf, uint16_t len);
int ec_master_frmw(ec_master_t* m, uint16_t adp, uint16_t ado, void* buf, uint16_t len);

/* Máquina de estados AL (constantes EC_STATE_* en el header) */
int ec_master_read_state(ec_master_t* m, uint16_t adp, uint8_t* state, uint16_t* status_code);
int ec_master_request_state(ec_master_t* m, uint16_t adp, uint8_t state, uint32_t timeout_us);
int ec_master_statecheck(ec_master_t* m, uint16_t adp, uint8_t req_state, uint32_t timeout_us);
int ec_master_write_state(ec_master_t* m, uint16_t adp, uint8_t state);
int ec_master_request_all_states(ec_master_t* m, uint8_t state, uint32_t timeout_us);

/* Relojes distribuidos (DC) */
status_t ec_master_config_dc(ec_master_t* master);
int  ec_master_sync0(ec_master_t* m, uint32_t index, bool act, uint32_t cycle_ns, int32_t shift_ns);
int  ec_master_sync01(ec_master_t* m, uint32_t index, bool act,
                      uint32_t cycle0_ns, int32_t shift0_ns,
                      uint32_t cycle1_ns, int32_t shift1_ns);
int64_t ec_master_dc_time(const ec_master_t* master);

/* Ciclo de datos de proceso (PDO) */
int ec_master_send_processdata(ec_master_t* master);
int ec_master_receive_processdata(ec_master_t* master, uint32_t timeout_us);

/* Buzón / CoE (SDO) */
status_t ec_master_sdo_read(ec_master_t* m, uint32_t slave_index,
                            uint16_t index, uint8_t subindex,
                            void* out, uint32_t* size, uint32_t timeout_us);
status_t ec_master_sdo_write(ec_master_t* m, uint32_t slave_index,
                             uint16_t index, uint8_t subindex,
                             const void* in, uint32_t size, uint32_t timeout_us);

/* Diagnóstico */
uint16_t ec_master_working_counter(const ec_master_t* master);
uint16_t ec_master_expected_wkc(const ec_master_t* master);
uint64_t ec_master_frames_sent(const ec_master_t* master);
uint64_t ec_master_frames_lost(const ec_master_t* master);

/* Datagramas crudos (protocolo avanzado) */
int ec_master_send(ec_master_t* m, const uint8_t* datagrams, uint32_t len);
int ec_master_recv(ec_master_t* m, uint8_t* buffer, uint32_t bufsize, uint32_t timeout_us);

/* Construcción/parseo de datagramas y cabecera (helpers puros) */
uint32_t ec_datagram_build(uint8_t* out, uint32_t out_size, /* ... */);
uint32_t ec_datagram_parse(const uint8_t* in, uint32_t in_len, /* ... */);
uint16_t ec_frame_header(uint8_t out[2], uint16_t datagram_bytes);

/* Enumeración de interfaces de red */
uint32_t ec_interface_count(void);
const ec_interface_t* ec_interface(uint32_t index);
int ec_interface_index(const char* name);
```

### 7.2 EtherTux (`protocols/ethertux.h`)

EtherTux usa el EtherType propio `0x88B5` sobre NICs/switches Ethernet estándar.
Además del maestro, el header expone módulos independientes (QoS, planificador,
FEC, topología, sincronía, buzón, FRM, admisión de IDs locales).

```c
typedef struct et_master et_master_t;

/* Ciclo de vida */
et_master_t* et_master_create(void);
void         et_master_destroy(et_master_t* master);
status_t et_master_open(et_master_t* master, const char* ifname);        /* 1 Gbps / 1 ms */
status_t et_master_open_ex(et_master_t* master, const char* ifname,
                           uint64_t link_bps, uint32_t cycle_ns);
status_t et_master_open_auto(et_master_t* master, const char* ifname);   /* detecta 1G..10G */
void     et_master_close(et_master_t* master);
bool     et_master_is_open(const et_master_t* master);
const char* et_master_interface(const et_master_t* master);
uint64_t et_link_speed_bps(const char* ifname);

/* Asociación de módulos opcionales (sin tomar propiedad) */
status_t et_master_attach_scheduler(et_master_t* m, et_sched_t* sched);
status_t et_master_attach_topology(et_master_t* m, et_topology_t* topo);
status_t et_master_attach_sync(et_master_t* m, et_sync_t* sync);
status_t et_master_attach_esm(et_master_t* m, et_esm_t* esm);
status_t et_master_attach_mbx(et_master_t* m, et_mbx_t* mbx);
status_t et_master_attach_frm(et_master_t* m, et_frm_t* frm);

/* QoS y FEC */
status_t et_master_set_qos(et_master_t* m, const et_qos_config_t* cfg);
status_t et_master_set_fec(et_master_t* m, et_fec_mode_t mode);

/* Transmisión */
status_t et_master_send(et_master_t* m, uint8_t priority, et_type_t type,
                        uint8_t flow_id, const void* payload, uint16_t len);
status_t et_master_send_to(et_master_t* m, uint16_t dest_id, uint8_t priority,
                           et_type_t type, uint8_t flow_id,
                           const void* payload, uint16_t len);          /* unicast por ID local */
status_t et_master_send_zerocopy(et_master_t* m, uint8_t priority, et_type_t type,
                                 uint8_t flow_id, const void* payload, uint16_t len);
int      et_master_send_batch(et_master_t* m, const et_batch_item_t* items, uint32_t count);
status_t et_master_send_at(et_master_t* m, uint8_t priority, et_type_t type,
                           uint8_t flow_id, const void* payload, uint16_t len,
                           uint64_t tx_deadline_ns);                    /* SO_TXTIME */
status_t et_master_send_aggregated(et_master_t* m, uint8_t priority, uint8_t flow_id,
                                   const et_flow_entry_t* entries, uint32_t count);
status_t et_master_send_mailbox(et_master_t* m, uint8_t channel,
                                const void* data, uint16_t len, uint8_t p4_occupancy_percent);
status_t et_master_send_fec_block(et_master_t* m, uint8_t priority, uint8_t flow_id,
                                  const uint8_t* const* data, uint32_t count, uint32_t len);
int      et_master_recv(et_master_t* m, et_header_t* hdr,
                        void* payload, uint32_t bufsize, uint32_t timeout_us);

/* Modo de transmisión (llamada al sistema vs. anillo en user space) */
typedef enum { ET_TX_AUTO = 0, ET_TX_SYSCALL = 1, ET_TX_RING = 2 } et_tx_mode_t;
status_t et_master_set_tx_mode(et_master_t* m, et_tx_mode_t mode);
bool     et_master_tx_ring_active(const et_master_t* master);

/* ID local determinista (Nivel 2) */
status_t et_master_enable_local_ids(et_master_t* m, const et_aalid_config_t* cfg);
status_t et_master_set_local_id(et_master_t* m, uint16_t id);
uint16_t et_master_local_id(const et_master_t* master);
status_t et_master_admit_node(et_master_t* m, const uint8_t mac[6], uint32_t nonce,
                              uint64_t now_ms, uint16_t* out_id, et_aalid_result_t* out_result);
uint32_t et_master_expire_local_ids(et_master_t* m, uint64_t now_ms);
bool     et_master_accepts_destination(const et_master_t* m, const uint8_t mac[6]);
et_aalid_t* et_master_aalid(et_master_t* master);

/* Nodos, heartbeat y estadísticas */
uint32_t et_master_node_count(const et_master_t* master);
bool     et_master_node(const et_master_t* m, uint32_t index, et_node_t* out);
uint32_t et_master_heartbeat(et_master_t* m, uint64_t now_ns);
uint16_t et_master_last_wkc(const et_master_t* master);
status_t et_master_rtt_sync(et_master_t* m, const uint8_t mac[6], uint32_t rtt_ns);
status_t et_master_stats(const et_master_t* m, et_master_stats_t* out);
void     et_master_reset_stats(et_master_t* master);
```

**Módulos auxiliares** (cada uno con su propio ciclo de vida `*_create`/`*_destroy`):

| Módulo | Tipo | API representativa |
|--------|------|--------------------|
| FEC Reed-Solomon | `et_fec_t` | `et_fec_create(k,n)`, `et_fec_create_mode(mode)`, `et_fec_encode`, `et_fec_decode`, `et_fec_overhead_percent` |
| QoS | `et_qos_t` | `et_qos_create`, `et_qos_default_config`, `et_qos_configure`, `et_qos_admit`, `et_qos_backpressure`, `et_qos_stats` |
| Planificador | `et_sched_t` | `et_sched_create(cycle_ns, link_bps)`, `et_sched_set_windows`, `et_sched_add_slot`, `et_sched_window_at`, `et_sched_can_transmit` |
| Topología | `et_topology_t` | `et_topology_create`, `et_topology_upsert`, `et_topology_find`, `et_topology_on_frame`, `et_topology_tick` |
| Sincronía | `et_sync_t` | `et_sync_create`, `et_sync_configure`, `et_sync_process_report`, `et_sync_drift_ppb`, `et_sync_build_calibrated` |
| Buzón (MBX) | `et_mbx_t` | `et_mbx_create`, `et_mbx_begin`, `et_mbx_next_segment`, `et_mbx_on_ack`, `et_mbx_retry_due` |
| FRM (redundancia) | `et_frm_t` | `et_frm_create`, `et_frm_should_duplicate`, `et_frm_note_rx`, `et_frm_fail_path`, `et_frm_active_path` |
| Admisión IDs | `et_aalid_t` | `et_aalid_create`, `et_aalid_admit`, `et_aalid_lookup`, `et_aalid_heartbeat`, `et_aalid_save/load` |
| Wire helpers | — | `et_header_build`, `et_pdu_build`, `et_pdu_parse`, `et_crc`, `et_wire_frame_bytes`, `et_wire_pps`, `et_type_name` |

### 7.3 Protocolos Genéricos (`protocols/protocol.h`)

La selección de protocolo es **mutuamente excluyente por instancia** y se resuelve
**en tiempo de configuración** (variable de entorno `PROTOCOL`, fichero o CLI); no
cambia en ejecución. El header define un enum simple y helpers de selección, no
una abstracción de envío/recepción.

```c
typedef enum {
    PROTOCOL_ETHERCAT = 0,
    PROTOCOL_ETHERTUX  = 1
} protocol_t;

protocol_t  protocol_default(void);              /* EtherCAT */
protocol_t  protocol_from_string(const char* name);  /* "ethercat"/"ethertux", case-insensitive */
const char* protocol_name(protocol_t protocol);   /* nombre canónico, nunca NULL */
protocol_t  protocol_from_env(void);              /* lee PROTOCOL; ETHERCAT por defecto */
```

---

## 8. Gestión de Memoria

### 8.1 Mem Pool (Pool Pre-asignado)

```c
typedef struct mem_pool mem_pool_t;

/* Ciclo de vida estático (recomendado para rutas RT) */
status_t mem_pool_init(mem_pool_t* pool, uint32_t pool_size, uint32_t block_size);

/* Variante extendida estática: hugepage + NUMA-local (RT-3 + PF-5) */
status_t mem_pool_init_ex(mem_pool_t* pool, uint32_t pool_size, uint32_t block_size,
                          bool hugepage, bool numa_local);

/* Ciclo de vida dinámico (heap; el tipo es opaco para el consumidor) */
mem_pool_t* mem_pool_create(uint32_t pool_size, uint32_t block_size);
mem_pool_t* mem_pool_create_ex(uint32_t pool_size, uint32_t block_size, bool hugepage, bool numa_local);
void mem_pool_delete(mem_pool_t* pool);            /* creados con mem_pool_create* */
void mem_pool_destroy(mem_pool_t* pool);           /* libera recursos del pool */

/* Operaciones de asignación */
void* mem_pool_alloc(mem_pool_t* pool);            /* O(1), lock-free */
void  mem_pool_free(mem_pool_t* pool, void* block);/* devolver a free-list */
uint32_t mem_pool_available(mem_pool_t* pool);     /* bloques libres */
uint32_t mem_pool_capacity(mem_pool_t* pool);      /* total de bloques */

/* RT-3: Hugepages y NUMA */
status_t mem_pool_prefault(mem_pool_t* pool);      /* tocar todos los bloques */
status_t mem_lock_all(void);                       /* mlockall MCL_CURRENT|MCL_FUTURE */
void     mem_unlock_all(void);
size_t   mem_hugepage_size(void);                  /* 0 si no disponible */
int      mem_current_numa_node(void);              /* -1 si no determinable */
int      mem_numa_nodes(void);                     /* 1 si no NUMA */

/* Algoritmo */
* Free-list lock-free sin ABA: cada bloque tiene posición fija *
* Prefetch de caché durante alloc para ocultar latencia *
* NUMA-aware: mem_pool_create_ex / mem_pool_init_ex con hugepage+numa_local *
* WCET alloc: ~50-100 ns (sin page faults) *
```

> Nota: la memoria compartida **entre procesos** (shm/barriers POSIX) **no**
> forma parte de la API actual de `libtuxwarp`. Este módulo se limita a pools
> intra-proceso pre-asignados, *hugepages* y afinidad NUMA.

---

## 9. Optimizaciones SIMD

### 9.1 SIMD Abstraction Layer (`simd/simd.h`)

La capa SIMD expone una API **portable** y resuelve el *dispatch* **en tiempo
de ejecución**. El binario base se compila con la ISA base de la arquitectura
(x86-64: SSE2; AArch64: NEON; RV64: escalar), de modo que **la misma `.so`
funciona en cualquier CPU de esa arquitectura**, independientemente de las
extensiones SIMD que tuviera la máquina de *build*. Cada kernel acelerado se
aísla con `__attribute__((target(...)))`, se **verifica bit-exacto** contra la
referencia portable y, si aprueba, se publica una sola vez en `simd_init()`.

> Este modelo sustituye a la selección **en tiempo de compilación** anterior
> (`#if defined(__AVX512F__)` / `__AVX2__` / `ARCH_ARM64` + `#define simd_memcpy`),
> que ataba el binario a la CPU del host y provocaba `SIGILL` en destinos sin
> esas extensiones. Es el mismo contrato que aplica `hwaccel.c` (ver
> `docs/ACELERACION_HARDWARE_HAL.md`).

```c
/* API pública (implementada en src/simd/) — dispatch runtime, congelado en init */
API void        simd_init(void);          /* sondeo + verificación + publicación */
API const char* simd_backend_name(void);  /* "avx512"|"avx2"|"sse2"|"neon"|"portable" */
API uint32_t    simd_selftest(void);      /* 0=OK; si falla degrada a "portable" */

API void        simd_batch_zero(void* ptr, size_t count);
API void        simd_batch_copy(void* dst, const void* src, size_t count);
API void        simd_memcpy(void* __restrict__ dst, const void* __restrict__ src, size_t size);
API uint32_t    simd_hash(const void* data, size_t size);

/* Referencia portable del hash: SIEMPRE disponible, sin intrínsecos. */
static inline uint32_t simd_hash_fallback(const void* data, size_t size);
```

Observaciones reales del código:

- `simd_memcpy` **ya no es un macro**: es una función con *dispatch* runtime,
  invocable desde cualquier unidad de traducción sin acoplarse a la ISA base.
- `simd_batch_zero` / `simd_batch_copy` / `simd_memcpy` son **bit-exactos**
  respecto a `memset(...,0,n)` / `memcpy` para cualquier backend (cero y copia),
  por lo que el resultado no depende de la CPU; sólo cambia el coste.
- `simd_hash` es un hash **no criptográfico** cuyo valor lo **define el backend
  activo** y queda congelado en `simd_init()`: dentro de una misma ejecución el
  valor es estable, pero **no debe compararse entre máquinas** (no es un CRC ni
  una firma criptográfica).
- El *hash* mezcla **todas** las *lanes* (`_mm256_mullo_epi32` +
  `_mm256_xor_si256` con desplazamiento de 15 y reinyección de datos). Se evita
  `_mm256_mul_epu32`, que solo opera sobre *lanes* pares y hacía que 3/4 del
  buffer no influyeran en el hash (crítico para el CRC de WAL / *golden image*).
- El pliegue final combina las ocho *lanes* de 32 bits (`result[0] ^ … ^
  result[7]`), no solo dos.

### 9.2 Optimizaciones Conocidas

| Backend | Selección (runtime) | Comentario |
|---------|---------------------|------------|
| **AVX-512** | CPUID `AVX512F` + `XGETBV` (ZMM habilitado por el SO) | Bloques de 64 B; requiere `target("avx512f,avx2")` |
| **AVX2** | CPUID `AVX2` + `XGETBV` (YMM habilitado por el SO) | Bloques de 32 B; ruta base de `simd_hash` en x86 |
| **SSE2** | línea base x86-64 (siempre) | Bloques de 16 B |
| **NEON** | `ARCH_ARM64` (obligatorio en ARMv8-A) | Kernels `simd_*_neon`; SVE aún no activado |
| **Portable** | uso de `memcpy(3)`/`memset(3)` | Referencia universal; siempre disponible y bit-exacta |

*Detección de features:* `simd.c` sondea la CPU **en runtime** (CPUID leaf 1 +
leaf 7 y `XGETBV` en x86-64; línea base NEON en AArch64). En x86-64 **no** se
usan YMM/ZMM sin `OSXSAVE` + `XGETBV` válidos, para evitar `#UD`/`SIGILL`. La
selección final es la ruta **más rápida medida** entre las verificadas; si una
ruta acelerada no supera a la referencia de `libc` (p. ej. `memcpy` ya óptimo en
tamaños pequeños), se elige `"portable"`, lo cual es correcto y determinista.

---

## 10. Manejo de Errores y Determinismo

### 10.1 Principios de Determinismo

1. **Sin alloc en rutas calientes**: Toda memoria debe pre-asignarse
2. **Ramificación predecible**: Usar código branchless cuando sea posible
3. **Operaciones atómicas con ordenamiento explícito**: `memory_order_acquire`, `memory_order_release`, `memory_order_relaxed`
4. **WCET documentado**: Cada función crítica debe tener su WCET estimado
5. **Sin llamadas al sistema en bucles críticos**: *Fd* preparados antelación, *eventfd* para notificaciones

### 10.2 Patrones de Error Handling

```c
/* Pattern: Early Return with Cleanup */
status_t ejemplo_func(entrada_t* entrada) {
    if (unlikely(!entrada)) return ERROR_INVALID;
    if (unlikely(entrada->magic != ENTRY_MAGIC)) return ERROR_INVALID;
    
    // Preparar recursos
    recurso_t* rec = NULL;
    status_t ret = ERROR_MEMORY;
    
    rec = mem_pool_alloc(&entrada->pool);
    if (unlikely(!rec)) return ERROR_MEMORY;
    
    // Inicializar
    memset(rec, 0, sizeof(*rec));
    rec->status = ENTRY_PROCESSING;
    
    // Operación principal
    ret = procesar_entrada(entrada, rec);
    if (unlikely(ret != SUCCESS)) {
        mem_pool_free(&entrada->pool, rec);
        return ret;
    }
    
    // Éxito
    entrada->procesadas++;
    return SUCCESS;
}

/* Pattern: Assert con condición de compilación (ilustrativo) */
#ifdef TUXWARP_DEBUG
#define TW_ASSERT(cond) ((cond) ? (void)0 : __tuxwarp_panic(__FILE__, __LINE__))
#else
#define TW_ASSERT(cond) ((void)0)
#endif
```

### 10.3 WCET Documentation Template

```c
/*!
 * \brief Registrar latencia en histograma
 * \param h Histograma
 * \param latency_ns Latencia en ns
 * \return Void
 * \WCET O(1), ~50 ns (sin división, uso de recíproco multiplicativo)
 * \branchless División-free mediante multiplicación por constante reciprocal
 * \pre h debe estar inicializado con hist_init()
 * \post h->count incrementado, buckets actualizados
 * \note No thread-safe: sincronización externa requerida
 */
```

### 10.4 Sanitizers y Testing

```bash
# Compilación con sanitizers (para testing, NO en producción RT)
gcc -std=c11 -O1 -g -fsanitize=undefined,address -fno-omit-frame-pointer test.c -o test_asan

# Verificar WCET con perf
perf record -g ./app
perf report

# Tracing ftrace
echo 1 > /sys/kernel/tracing/events/enable
```

---

## 11. Patrones de Diseño y Mejores Prácticas

### 11.1 Pattern: Producer-Consumer with Ring Buffer

```
+--------------------+      +----------------------+
|   Producer Thread  | ---> |      Ring Buffer     |
+--------------------+      +----------------------+
        ^                               ^
        |                               |
        |   ring_push()                 |   ring_pop()
        |                               |
+--------------------+      +----------------------+
|   Consumer Thread  | <--- |      Ring Buffer     |
+--------------------+      +----------------------+
```

*Usado para: Interrupciones → proceso, logging, frame passing EtherCAT*

### 11.2 Pattern: Double-Buffering

```
Buffer A          Buffer B
  │                     │
  └─[Producto 1]──→     │
              │       │
              └─[Producto 2]──→
```

*Usado para: DMA transfers, pantalla, salida de audio*

### 11.3 Pattern: Watchdog Heartbeat

```
Aplicación         Watchdog Timer
  │                    │
  └─kick()────────────→│
          │            │
          └─timeout_ns──┘
          
* Si el watchdog expira → reinicio seguro o fallback *
```

El *heartbeat* en proceso (`watchdog_t` + `watchdog_kick`, RS-4) solo detecta
que la aplicación dejó de avanzar; si se cuelga el propio proceso o el kernel,
no protege. Para cerrar el lazo se añade el **watchdog de hardware**
(`watchdog_hw_t` + `watchdog_hw_open/pet/close`), que arma `/dev/watchdog`
(`WDIOC_SETTIMEOUT`) y reinicia el SoC de forma determinista si no se alimenta
dentro de `timeout_s`. `watchdog_hw_close(disarm=true)` intenta la *magic
close* (`'V'`); con un kernel `CONFIG_WATCHDOG_NOWAYOUT` el cierre no impide el
reinicio. Requiere `CAP_SYS_ADMIN`/root. `pet` es una escritura de 1 byte
(~0.5-2 µs): debe ejecutarse desde un hilo de supervisión, **nunca** en el bucle
de datos de alta frecuencia.

### 11.4 Pattern: Observer Pattern

```
Sujeto (Subject)
  │
  ├───[register]─────┼─── Observador 1
  │                 │
  │                 └─── Observador 2
  │
  └───[notify]──────┼─── Notificación a todos
```

*Usado para: Eventos de sistema, cambios de estado, telemetría*

### 11.5 Pattern: Resource Acquisition Is Initialization (RAII) en C

```c
typedef struct {
    mem_pool_t* pool;
    handle_t handle;
    bool allocated;
} resource_guard_t;

#define RESOURCE_GUARD_INIT(pool, handle) \
    { .pool = (pool), .handle = (handle), .allocated = false }

status_t resource_guard_acquire(resource_guard_t* guard) {
    if (unlikely(!guard)) return ERROR_INVALID;
    guard->allocated = true;
    return SUCCESS;
}

void resource_guard_release(resource_guard_t* guard) {
    if (unlikely(!guard)) return;
    if (guard->allocated) {
        mem_pool_free(guard->pool, (void*)guard->handle);
        guard->allocated = false;
    }
}

/* Uso */
resource_guard_t guard = RESOURCE_GUARD_INIT(pool, handle);
if (resource_guard_acquire(&guard) == SUCCESS) {
    // ... operar ...
    resource_guard_release(&guard);  // limpieza automática
}
```

### 11.6 Pattern: Build-Time Configuration

Las opciones reales del proyecto se exponen como variables de CMake (no existe un
`config.h`). El siguiente bloque es un **esqueleto ilustrativo** de cómo se
mapearían a macros de preprocesador:

```c
/* Esquema ilustrativo (el proyecto real usa -D... en CMake) */
#define TW_ENABLE_SIMD 1            /* -DUSE_SIMD */
#define TW_ENABLE_TESTS 0           /* -DBUILD_TESTS */
#define TW_ENABLE_BENCHMARKS 0      /* -DBUILD_BENCHMARK */
#define TW_RING_CAPACITY 4096       /* RING_CAPACITY (include/concurrency/ring.h) */
#define TW_MPMC_QUEUE_CAPACITY 1024 /* MPMC_CAPACITY (include/concurrency/mpmc.h) */
#define TW_HISTOGRAM_BUCKETS 64     /* HIST_BUCKETS (include/api/rt.h) */
```

---

## 12. Procedimientos de Testing

### 12.1 Unit Testing

Las 11 suites se registran en CTest cuando `-DBUILD_TESTS=ON` (por defecto ON) y
se colocan en `build/tests/`.

```bash
# Configurar + compilar (incluye las suites por defecto)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel "$(nproc)"

# Ejecutar todas las suites vía CTest
ctest --test-dir build --output-on-failure

# O ejecutar un binario concreto (build/tests/<nombre>)
./build/tests/test_core
./build/tests/test_lockfree
./build/tests/test_rt
./build/tests/test_resilience
./build/tests/test_integration
./build/tests/test_network
./build/tests/test_hwaccel
./build/tests/test_ethertux
./build/tests/test_ethertux_v010
./build/tests/test_aalid
./build/tests/test_multi_nic
```

### 12.2 Microbenchmarks

El único ejecutable de benchmark es `bench` (fuente `tools/benchmark.c`), ubicado
en `build/bench/bench`. Se selecciona el modo con `--mode=` (ver
`benchmark_mode_t` en `libtuxwarp.h`: `latency`, `throughput`, `jitter`, `stress`,
`wcet`, `irq_smi`, `af_xdp`, `eventcount`).

```bash
# Configurar/compilar con -DBUILD_BENCHMARK=ON (por defecto ON)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel "$(nproc)"

# Modos de medición
./build/bench/bench --mode=latency    --duration=60
./build/bench/bench --mode=jitter     --duration=60
./build/bench/bench --mode=throughput --duration=60 --threads="$(nproc)"
./build/bench/bench --mode=stress     --duration=60 --threads="$(nproc)"
./build/bench/bench --mode=wcet       --duration=60
```

#### Modo `wcet` (medición formal)

A diferencia de `latency` (centrado en la media), `wcet` mide la **cola** de la
distribución del camino crítico `event_publish → event_subscribe`:

- Hilo único fijado a CPU 0 y elevado a `SCHED_FIFO` (si hay permiso).
- `warm-up` previo y reloj TSC (`get_timestamp_ns`) por muestra: sin `syscall`
  en el bucle, el instrumento no contamina lo medido.
- Histograma de 250 ns/bucket (cubre 16 µs) para caracterizar la cola; el
  máximo se registra aparte, de modo que el desbordamiento no lo oculta.
- El valor publicado como `WCET` es el **máximo observado**, una cota *inferior*
  verificable del peor caso real. Una cota *superior* rigurosa exige análisis
  estático (p. ej. aiT/AbsInt).

El informe de `metrics_report()` imprime `P50`, `P99`, `P999`, `P9999`, `WCET`,
`Best case`, `Jitter (max-min)` y un veredicto (`OK`/`EXCEEDED`) frente a
`LATENCY_TARGET_NS` (10 µs), además del recuento de `Latency spikes`.

### 12.3 Self-Tests (Compile-time / Runtime)

```c
/* Selftests incluidos en el framework */
status_t result;

/* Test de ring SPSC */
lockfree_stats_t ring_stats;
result = selftest_ring(1000000, &ring_stats);
if (result == SUCCESS) {
    printf("Ring test: produced=%lu, consumed=%lu, lost=%lu\n",
           ring_stats.produced, ring_stats.consumed, ring_stats.lost);
}

/* Test de bounded queue multi-producer */
lockfree_stats_t bq_stats;
result = selftest_bounded_queue(2, 2, 100000, &bq_stats);
if (result == SUCCESS) {
    printf("BQ test: produced=%lu, consumed=%lu, lost=%lu, dups=%lu\n",
           bq_stats.produced, bq_stats.consumed, bq_stats.lost, bq_stats.duplicates);
}

/* Test de histogramas */
hist_t hist;
hist_init(&hist, 1000);  /* bucket de 1us */
hist_record(&hist, 5000);
uint64_t mean = hist_mean_ns(&hist);
uint64_t wcet = hist_wcet_ns(&hist);
```

### 12.4 Integración / End-to-End Testing

La ejecución de suites + benchmarks + auditoría del entorno se orquesta con
`scripts/test_runner.sh` (usa CTest y `build/bench/bench`):

```bash
# Detectar la plataforma y ejecutar todo (quick por defecto)
./scripts/test_runner.sh --detect

# Forzar un perfil de SBC
./scripts/test_runner.sh --sbc x86-64

# Solo suites de test, sin benchmarks
./scripts/test_runner.sh --sbc rpi5 --ctest-only

# Modo completo/estrés con duración de benchmark
./scripts/test_runner.sh --sbc rpi5 --mode full --duration 30
```

Los resultados (logs de auditoría, `unit_tests.log`, `summary.txt`) se escriben en
`test_results/` por defecto.

### 12.5 Testing de Determinismo

```bash
# Medir WCET iterativo con el modo dedicado
for i in $(seq 1 100); do
    ./build/bench/bench --mode=wcet --duration=5 2>&1 | grep -i "wcet"
done | sort -n | tail -1

# Con perf
perf stat -e cycles,instructions ./build/bench/bench --mode=latency

# Jitter (p99/p99.9 sobre el histograma de latencia)
./build/bench/bench --mode=jitter --duration=30
```

---

## 13. Distribución SDK y Integración

### 13.1 Estructura SDK

```
/mnt/netac/MI_MUNDO/PROYECTOS/KLIPPER/PROYECTOS/TuxedoRT-Mojo/libtuxwarp/sdk/
├── lib/
│   ├── linux-arm64/
│   │   └── libtuxwarp.so.0.1.0
│   └── linux-x86_64/
│       └── libtuxwarp.so.0.1.0
├── include/
│   ├── api/
│   │   ├── abi.h
│   │   ├── bounded.h
│   │   ├── kernel_info.h
│   │   ├── resilience.h
│   │   ├── rt.h
│   │   ├── transport.h
│   │   └── tuxrt.h
│   ├── concurrency/
│   │   ├── mpmc.h
│   │   ├── obs.h
│   │   ├── ring.h
│   │   └── tuxwarp_sched.h
│   ├── hardware/
│   │   ├── hwaccel.h
│   │   ├── irq.h
│   │   ├── kernel.h
│   │   └── power.h
│   ├── memory/
│   │   └── mem.h
│   ├── protocols/
│   │   ├── ethercat.h
│   │   ├── ethertux.h
│   │   └── protocol.h
│   ├── simd/
│   │   └── simd.h
│   └── libtuxwarp/
│       └── libtuxwarp.h
├── share/
│   └── cmake/
│       └── libtuxwarp.cmake
├── package.json
├── README.md
```

> **Estado**: `sdk/` es la distribución **generada** tras compilar `libtuxwarp.so`
> (objetivo de instalación de CMake / script de empaquetado), conforme a la regla
> de generación automática de SDK del proyecto. El contenido declarativo del SDK
> (cabeceras en `include/`, módulos CMake en `share/cmake/`, `package.json` y
> `README.md`) se **versiona** en git; los binarios de `sdk/lib/` se regeneran con
> la compilación y no se versionan. Los ejemplos de consumo reales viven en
> `examples/mojo/framework/`
> (wrappers Mojo: `framework_core.mojo`, `ethercat_wrapper.mojo`,
> `ethertux_wrapper.mojo`, `observability_wrapper.mojo`, `resilience_wrapper.mojo`,
> `rt_handling.mojo`, `kernel_handling.mojo`, `sirc_wrapper.mojo`, etc.).

### 13.2 package.json (SDK)

```json
{
  "name": "libtuxwarp",
  "version": "0.1.0",
  "description": "TuxedoRT Mojo C ABI library for real-time systems",
  "main": "sdk/include/libtuxwarp/libtuxwarp.h",
  "scripts": {
    "test": "echo \"Error: no test specified\" && exit 1",
    "build": "cmake --build . --config Release"
  },
  "keywords": ["real-time", "deterministic", "ethercat", "ethertux"],
  "license": "Apache-2.0",
  "repository": {
    "type": "git",
    "url": "https://github.com/TuxedoRT/libtuxwarp"
  },
  "dependencies": {
    "mojo-ffi": "^1.0.0"
  },
  "engines": {
    "node": ">=14.0.0"
  }
}
```

### 13.3 README.md (SDK)

```markdown
# libtuxwarp SDK

## Install

```bash
# Linux x86_64
cd sdk
tar -xzf libtuxwarp-sdk-0.1.0-linux-x86_64.tar.gz
export LD_LIBRARY_PATH=sdk/lib/x86_64:$LD_LIBRARY_PATH

# Linux ARM64
cd sdk
tar -xzf libtuxwarp-sdk-0.1.0-linux-arm64.tar.gz
export LD_LIBRARY_PATH=sdk/lib/arm64:$LD_LIBRARY_PATH
```

## Quick Start

```c
#include <libtuxwarp/libtuxwarp.h>
#include <api/rt.h>

// Bridge setup
bridge_t bridge;
status_t ret = bridge_attach(&bridge, handle, sink, user);

// Histogram
hist_t hist;
hist_init(&hist, 1000);  /* 1 us buckets */
hist_record(&hist, 5000);
```

## API Stability

- **Major version bumps** introduce ABI breaks
- **Minor/patch** add functions at the end without breaking
- **Never remove** existing functions or types
- **New parameters** get default values

## Supported Platforms

- Linux x86_64 (Kernel 5.15+)
- Linux ARM64 (Kernel 5.10+)
- MAX 26.7+ (Mojo runtime optional)

## License

Apache License 2.0
```

### 13.4 CMake Modules SDK

El proyecto instala un paquete CMake `TuxWarp` (a `lib/cmake/TuxWarp`) con los
targets exportados (`TuxWarpTargets`) más `TuxWarpConfig.cmake`. También instala
`libtuxwarp.pc` para pkg-config.

```cmake
# --- Consumidor: importar la biblioteca vía el paquete TuxWarp ---
find_package(TuxWarp CONFIG REQUIRED)
target_link_libraries(mi_app PRIVATE TuxWarp::libtuxwarp)
```

### 13.5 Integración TypeScript / Mojo FFI

```typescript
// TypeScript wrapper example
import * as ffi from 'ffi-napi';
import { libtuxwarp } from './libtuxwarp';

const lib = libtuxwarp('sdk/lib/x86_64/libtuxwarp.so.0.1.0');

// bridge_attach
const bridge_attach = lib.functions.bridge_attach;
bridge_attach.types = {
    'return': ['int'],
    'args': ['pointer', 'unsigned long long', 'function', 'pointer']
};

// callback
const callback = new NativeFunction(
    sink_func,
    'int',
    ['pointer', 'pointer', 'pointer']
);

// Ejecutar
const handle = ...;  // handle nativo
bridge_attach(bridge, handle, callback, null);
```

### 13.6 Versionado y Changelog

```
# v0.1.0 (2026-01-15)
- Initial release
- Ring SPSC implementation
- Bounded MPMC queue
- EtherCAT master
- EtherTux master
- Histogram instrumentation
- Watchdog subsystem
- Memory pool with hugepage support
- SIMD optimizations (AVX2/NEON)
- MPMC queue with D. Vyukov algorithm
- SDK generation infrastructure

# v0.0.1 (2025-06-20)
- Internal development
- Core architecture
- Basic protocols
```

---

## Anexos

### A. Glosario de Terminología

| Término | Definición |
|---------|------------|
| **WCET** | *Worst-Case Execution Time*, tiempo de ejecución en peor caso |
| **SPSC** | *Single Producer - Single Consumer*, cola unidireccional |
| **MPMC** | *Multi-Producer - Multi-Consumer*, cola multi-productor/consumidor |
| **lock-free** | Estructura que progresa sin bloqueos, pero sin garantías de justicia |
| **lock-step** | Ejecución sincronizada paso a paso (opuesto a lock-free) |
| **hugepages** | Páginas de memoria grandes (2MB/1GB) para reducir TLB misses |
| **NAPI** | *Network API*, driver de red eficiente para Linux |
| **ftrace** | Tracer del kernel Linux |
| **eventfd** | File descriptor para notificaciones eficientes entre hilos |
| **A-BA problem** | *Alphanumeric Bitwise Operation* problem en estructuras lock-free |
| **cache line** | Línea de caché típicamente 64 bytes en arquitecturas modernas |
| **false sharing** | Cuando diferentes hilos escriben en variables que comparten línea de caché |
| **prefetch** | Intrínseco para cargar datos a caché antes de usarlos |
| **ABA problem** | Problema de concurrency donde valor cambia de A→B→A |
| **deterministic** | Comportamiento predecible, mismo input → mismo output + timing |
| **RT** | *Real-Time*, sistema con deadline guarantees |
| ** ABI** | *Application Binary Interface*, contrato a nivel binario |

### B. Guía Rápida de Comandos

```bash
# Build completo (biblioteca + tests + benchmark)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel "$(nproc)"

# Build por SBC / cruzada (resuelve flags y toolchain)
./scripts/build.sh --list
./scripts/build.sh --detect --release

# Install (genera el árbol sdk/)
cmake --install build --prefix sdk
ls sdk/

# Run tests (11 suites vía CTest, en build/tests/)
ctest --test-dir build --output-on-failure

# Run benchmarks (único binario: build/bench/bench)
./build/bench/bench --mode=latency --duration=60

# Auditoría de tiempo real + tests + bench por SBC
./scripts/test_runner.sh --detect --mode full

# WCET analysis
perf record -g ./build/bench/bench --mode=latency
perf report

# Debug
gdb ./build/bench/bench
(gdb) break hist_record
(gdb) run
(gdb) info registers

# Clean
rm -rf build test_results
```

### C. Referencia Rápida de Errores

`status_t` (definido en `libtuxwarp/libtuxwarp.h`):

```
  0: SUCCESS           - Operación exitosa
 -1: ERROR_INIT        - Fallo de inicialización
 -2: ERROR_MEMORY      - Fallo de memoria
 -3: ERROR_CPU         - Fallo/afinidad de CPU
 -4: ERROR_TIMEOUT     - Tiempo excedido
 -5: ERROR_INVALID     - Parámetro inválido
 -6: ERROR_NO_HARDWARE - Hardware no disponible
 -7: ERROR_NOTSUP      - No soportado en este kernel/HW
 -8: ERROR_STATE       - Estado inválido para la operación
 -9: ERROR_IO          - Error de E/S
-10: ERROR_CORRUPT     - Corrupción de integridad (CRC/ECC)
-11: ERROR_FULL        - Recurso lleno (cola/ring)
-12: ERROR_BACKPRESSURE- El productor debe reducir la tasa
-13: ERROR_DROPPED     - Descartada por política best-effort
-14: ERROR_NOTFOUND    - Nodo/flujo/canal no registrado
```

### D. Licencia

```
Copyright (c) 2024-2026 TuxedoRT Project

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
```

---

**Fin del Manual de Desarrollo TuxedoRT-Mojo**

---
*Documento generado automáticamente. Para actualizaciones, consultar la sección de versionado y los changelogs del proyecto.*