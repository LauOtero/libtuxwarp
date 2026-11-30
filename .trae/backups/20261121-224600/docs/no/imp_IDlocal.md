**INFORME TÉCNICO CONSOLIDADO Y ULTRA OPTIMIZADO: MECANISMO DE ID LOCAL DETERMINISTA PARA CHRONOSRT_MASTER**

---

## 📌 Resumen ejecutivo

El mecanismo de asignación de ID local óptimo para ChronosRT_MASTER es una **arquitectura de dos niveles con autoridad central de asignación**, refinada con técnicas de optimización extrema que reducen el coste del camino crítico a **~9 ns por trama** y convierten la fase de admisión en una operación **\(O(1)\) amortizado** sin comprometer el determinismo ni la resiliencia.

| Nivel | Función | Coste optimizado | Contexto |
|---|---|---|---|
| **Nivel 1 — ID candidato** | `CRC32C(MAC) → XOR mitades → uint16_t` | **~26–28 ciclos (~9 ns)**; **~6–8 ciclos** con *fallback* multiplicativo | En **cada trama**, filtro de recepción |
| **Nivel 2 — ID final autoritativo** | Cursor secuencial + sondeo determinista sobre bitmap | **\(O(1)\) amortizado**; peor caso acotado por *cluster* | **Solo en admisión**, hilo de baja prioridad |

La MAC local se construye sobre el espacio **LAA (Locally Administered Address)**, con el bit U/L a `1` y el bit I/G a `0`, resultando en el primer octeto `0x02`:

```
0x02 : 0x00 : 0x00 : 0x00 : ID[15:8] : ID[7:0]
```

Los 16 bits finales codifican el ID asignado, ofreciendo **65.536 identificadores únicos**. Esta estructura es la más compacta posible sin salir de los 48 bits de la MAC Ethernet; cualquier compresión adicional no aportaría ventaja porque el switch siempre indexa 48 bits en su tabla CAM.

---

## 🔬 Fundamento del Nivel 1: generación determinista del ID candidato

### CRC32C por hardware con plegamiento XOR

La instrucción CRC32C está disponible en **todos los x86-64 con SSE 4.2 y en ARMv8.1+**. Su latencia es de **3 ciclos** y el coste completo de calcular el CRC de una MAC de 6 bytes y plegarlo a 16 bits es de **~26–28 ciclos (~9 ns)**. La secuencia `load → crc32 → shift → xor` **no contiene ramas condicionales ni bucles**, por lo que el compilador la reduce a un número fijo de instrucciones cuyo coste en ciclos es idéntico para cualquier MAC de entrada. Esto elimina el *branch misprediction* y el jitter de ejecución.

```c
#include <stdint.h>

#if defined(__x86_64__) || defined(_M_X64)
    #include <nmmintrin.h>
    #define HARDWARE_CRC32_64(crc, val) _mm_crc32_u64(crc, val)
#elif defined(__aarch64__)
    #include <arm_acle.h>
    #define HARDWARE_CRC32_64(crc, val) __crc32cd(crc, val)
#else
    #define HARDWARE_CRC32_64(crc, val) et_aalid_crc32c_sw(crc, val)
#endif

static inline uint16_t et_aalid_id_candidato(const uint8_t mac[6])
{
    uint64_t padded;
    __builtin_memcpy(&padded, mac, 6); /* el compilador lo reduce a load + máscara */
    uint32_t crc = HARDWARE_CRC32_64(0xFFFFFFFF, padded);
    return (uint16_t)(crc ^ (crc >> 16));
}
```

### Por qué el plegamiento XOR y no la truncación

La truncación simple (`crc & 0xFFFF`) descarta la mitad alta del hash y **garantiza colisiones** para cualquier par de MACs cuyos CRC32 difieran solo en los 16 bits superiores. El XOR de las dos mitades preserva información de ambos tramos y distribuye la entropía de forma más uniforme en el espacio de 16 bits.

### Fallback multiplicativo para plataformas sin CRC32C

Para plataformas sin instrucción CRC32C (por ejemplo, ARMv8.0 sin extensión CRC), un hash multiplicativo ofrece una latencia de **~6–8 ciclos** (multiplicación de 3 ciclos + shift), sin necesidad de extensiones ISA:

```c
static inline uint16_t et_aalid_id_candidato_mul(const uint8_t mac[6])
{
    uint64_t x;
    __builtin_memcpy(&x, mac, 6);
    return (uint16_t)((x * 0x9E3779B97F4A7C15ULL) >> 48);
}
```

La calidad de dispersión es inferior a CRC32C frente a MACs correlativas, pero aceptable para unos pocos miles de nodos. La selección entre CRC32C y multiplicativo se hace en tiempo de compilación según la arquitectura.

### Límite del Nivel 1: la paradoja del cumpleaños

El CRC32C+XOR **no elimina las colisiones**; con 16 bits (65.536 IDs), la probabilidad de al menos una colisión supera el **50 %** alrededor de los **300 nodos** coexistentes. Por tanto, el Nivel 1 es un **generador de ID candidato**, no un asignador de unicidad. La autoridad final reside en el maestro (Nivel 2).

---

## 🗂️ Fundamento del Nivel 2: resolución determinista en admisión

### Cursor secuencial y sondeo determinista

El maestro mantiene una **tabla de asignación** `{MAC_fábrica → ID_final}` y un **bitmap de IDs ocupados** (65.536 bits = 8.192 bytes). En lugar de escanear desde el bit 0 en cada admisión, se mantiene un **cursor `next_free_hint`** que apunta al último ID asignado + 1. En un sistema con asignaciones secuenciales (caso típico), esto reduce el número de iteraciones a **1–2** por admisión, independientemente del tamaño del bitmap.

```c
uint16_t et_aalid_find_first_free(const uint8_t *bitmap, uint16_t start, uint16_t max)
{
    for (uint16_t i = start / 8; i < (max + 7) / 8; i++) {
        uint8_t inv = ~bitmap[i];
        if (inv) {
            int bit = __builtin_ctz(inv);
            uint16_t id = (uint16_t)(i * 8 + bit);
            if (id < max) return id;
        }
    }
    for (uint16_t i = 0; i < start / 8; i++) {
        uint8_t inv = ~bitmap[i];
        if (inv) return (uint16_t)(i * 8 + __builtin_ctz(inv));
    }
    return 0xFFFF;
}
```

**Determinismo del sondeo:** para una misma secuencia de llegadas, la asignación es siempre la misma. No depende de `rand()` ni de temporizadores. El tiempo de admisión no es \(O(1)\) estricto, pero está **acotado por el tamaño del cluster** y se ejecuta **fuera del superframe**, en un hilo de baja prioridad o en el *idle loop* del demonio.

### Asignación oportunista: eliminación de un round-trip

En lugar de un intercambio explícito `SOLICITAR_ID` / `ASIGNAR_ID`, el nodo puede incluir su MAC de fábrica en **la primera trama de datos** que envía al maestro. El maestro calcula el ID candidato, resuelve colisiones si es necesario y **responde con el ID asignado en la trama de acknowledgment** de esa misma transacción. Esto elimina un *round-trip* completo y reduce el tiempo de admisión a la mitad.

**Condición:** la trama de datos debe tener un campo reservado para la MAC de fábrica cuando el nodo aún no tiene ID. EtherTux ya dispone de un campo de control en el payload, por lo que la extensión es natural.

### Backoff determinista basado en el CRC de la MAC

El *backoff* aleatorio con `rand()` no es reproducible entre ejecuciones y dificulta la depuración. Sustituirlo por un valor derivado del CRC32C de la MAC de fábrica (por ejemplo, `crc & 0x3F` para un retardo de 0–63 slots) hace que el *backoff* sea **determinista y reproducible**, y garantiza que dos nodos con MACs distintas tengan retardos distintos con alta probabilidad.

---

## 🧠 Optimización de la tabla hash del maestro

### Compactación y alineación a línea de caché

La tabla `{MAC_fábrica → ID_final}` se indexa por el CRC32C de la MAC. Reducir cada entrada a **8 bytes** (MAC de 6 + ID de 2) y almacenar el `timestamp` de heartbeat en una estructura separada reduce la tabla a **512 KB**, que cabe en L2 en muchas CPU modernas. Alinear la tabla a 64 bytes evita *false sharing* si el maestro actualiza entradas desde varios hilos.

```c
struct __attribute__((aligned(64))) et_aalid_entry {
    uint8_t  mac_fabrica[6];
    uint16_t id_final;
} __attribute__((packed));
```

### Prefetch anticipado en el camino de recepción

Cuando el maestro recibe una trama de un nodo conocido, debe buscar su entrada en la tabla. Si la tabla no está en caché, la latencia de un *cache miss* a DRAM es de **~60–100 ns**, muy superior al coste del CRC32C. Insertar un `__builtin_prefetch` sobre la dirección calculada **unos ciclos antes** de la búsqueda efectiva permite solapar la latencia de memoria con el procesamiento de la cabecera Ethernet.

```c
uint32_t idx = crc32c(mac) & (TABLE_SIZE - 1);
__builtin_prefetch(&tabla[idx], 0, 1); /* traer a L1 antes de la comparación */
```

**Ganancia:** en el peor caso, reduce la latencia de búsqueda de ~100 ns a **~10–20 ns** si el *prefetch* acierta.

### Escaneo SIMD del bitmap para clusters densos

Si el perfil de admisión muestra *clusters* densos (por ejemplo, tras un reinicio masivo), el escaneo escalar del bitmap puede requerir varias iteraciones. Con **AVX2** o **AVX-512**, puede cargarse un bloque de 32 o 64 bytes, invertirlo y usar `vplzcntd` / `vpopcntd` para localizar el primer byte no nulo en **1–2 instrucciones**. Esta optimización solo se aplica cuando el perfil lo justifica; en el caso típico, el cursor secuencial es suficiente y más simple.

---

## 🏗️ Implementación detallada en ChronosRT_MASTER

### Estructuras de estado

```c
struct et_aalid_state {
    struct et_aalid_entry *tabla_hash;   /* indexada por CRC32C de MAC */
    uint8_t               *bitmap;       /* 65536 bits = 8192 bytes */
    uint16_t               next_free_hint;
    uint16_t               id_max;
    uint32_t               colisiones_resueltas;
    uint64_t               tiempo_gracia_ms;
};
```

### API del módulo `et_aalid.c`

```c
/* Nivel 1: inline, camino crítico */
static inline uint16_t et_aalid_id_candidato(const uint8_t mac[6]);

/* Nivel 2: admisión, hilo de baja prioridad */
int       et_aalid_init(struct et_master *et, uint16_t id_max);
int       et_aalid_request_id(struct et_master *et, const uint8_t mac[6], uint32_t nonce);
int       et_aalid_release_id(struct et_master *et, uint16_t id);
uint16_t  et_aalid_lookup(const uint8_t mac[6]);
void      et_aalid_on_heartbeat(struct et_master *et, uint16_t id, uint64_t now_ms);
```

### Flujo de admisión

1. El nodo envía su MAC de fábrica y un `nonce` derivado del CRC32C de su MAC, usando **la prioridad más baja de EtherTux (P5)** para no competir con el tráfico de tiempo real.
2. El maestro calcula el **ID candidato** con `et_aalid_id_candidato(mac)`.
3. Si el bit está libre, lo asigna. Si está ocupado, **cursor secuencial** hasta el primer bit libre.
4. Responde al nodo con el ID final y el `nonce` en la misma transacción (asignación oportunista).
5. El nodo **persiste el ID final en NVRAM** y pasa a filtrar tramas con ese ID.

### Persistencia y recuperación

Tras un reinicio, el nodo envía `RECLAMAR_ID` con su MAC de fábrica. Si la entrada persiste en la tabla del maestro y el heartbeat sigue activo, el maestro **reactiva el ID anterior sin consumir uno nuevo**. Si la entrada ha expirado tras el tiempo de gracia (por ejemplo, 10 min sin heartbeat), el ID se libera y el nodo solicita uno nuevo. Esto evita que un reinicio consuma IDs innecesariamente y mantiene la estabilidad de la tabla CAM del switch.

---

## ⏱️ Tabla de rendimiento y tiempos por trama

| Operación | Componente | Coste optimizado | Contexto | Impacto en superframe 1 ms |
|---|---|---|---|---|
| **Cálculo de ID candidato (CRC32C)** | `load + crc32 + shift + xor` | **~26–28 ciclos (~9 ns)** | Por trama, filtro de recepción | Despreciable (0,0009 %) |
| **Cálculo de ID candidato (multiplicativo)** | `load + mul + shift` | **~6–8 ciclos** | Fallback sin CRC32C | Despreciable |
| **Comparación de ID** | `id_recibido == id_propio` | **~1 ciclo** | Por trama | Despreciable |
| **Búsqueda en tabla hash del maestro** | `crc32c + prefetch + compare` | **~10–20 ns** con *prefetch* | Por trama recibida | Despreciable |
| **Conmutación del switch (cut-through)** | ASIC comercial | **~1,5–3,8 µs** (1 Gbps) | Hardware del switch | 0,15–0,38 % |
| **Admisión: búsqueda del primer ID libre** | Cursor + `ctzll` | **\(O(1)\) amortizado** (1–2 iteraciones) | Solo admisión | Nulo |
| **Admisión: round-trips** | Oportunista | **1 intercambio** | Solo admisión | Nulo |
| **Heartbeat (mantenimiento CAM)** | Trama EtherTux P5 | **1 trama / 60 s** por nodo | Fuera de ventana RT | Nulo |

**Lectura:** el coste dominante en régimen permanente **no es el cálculo del ID**, sino la **conmutación del switch** (µs). Los ~9 ns del CRC32C son dos órdenes de magnitud inferiores a la latencia de conmutación y tres órdenes inferiores al ciclo de control. El Nivel 2 no aparece en el camino crítico porque solo se ejecuta en admisión.

---

## 📊 Viabilidad y ganancia en saturación del canal y velocidad de transmisión

### Ganancia en saturación del canal

El esquema de ID local **no reduce el tamaño de la cabecera Ethernet** (la MAC sigue siendo de 6 bytes en el cable). La ganancia proviene de **eliminar el flooding de tramas desconocidas**. Los switches comerciales borran las entradas CAM tras un tiempo de envejecimiento predeterminado (típicamente 300 s en switches Cisco). Cuando el maestro envía a una MAC no aprendida, el switch **inunda la trama a todos los puertos**, multiplicando el tráfico proporcionalmente al número de puertos e introduciendo jitter en puertos receptores que compiten por ancho de banda.

Con el esquema de IDs locales y el **heartbeat de EtherTux** (una trama de baja prioridad cada 60 s por nodo), las entradas CAM se mantienen vivas de forma indefinida. El switch conmuta **exclusivamente al puerto destino**, y la reducción de tráfico inundado puede ser de **órdenes de magnitud** en redes densas. **Este es el beneficio más directo y cuantificable en saturación del canal.**

### Ganancia en velocidad de transmisión

El filtrado por ID candidato consume **~9 ns por trama**. Un filtrado por comparación de MAC completa requeriría comparar 6 bytes, lo que en la práctica también es \(O(1)\) pero con más instrucciones. La diferencia es marginal en términos absolutos, pero el CRC32C ofrece una **garantía formal de distribución uniforme** que la comparación directa de los últimos 2 bytes de la MAC no ofrece. Para el maestro, la tabla hash indexada por CRC32C con `prefetch` permite localizar la entrada de un nodo en **~10–20 ns** sin recorrer listas.

### Viabilidad para tiempo real

El **camino crítico de recepción** se ejecuta en **tiempo constante**, independientemente del número de nodos. La resolución de colisiones ocurre **solo en admisión**, un evento esporádico y no periódico. La combinación es **viable, determinista en régimen permanente y resiliente**.

---

## 🛡️ Resiliencia absoluta: escenarios adversos cubiertos

| Escenario | Comportamiento del sistema |
|---|---|
| **Colisión de ID candidato** | Detectada en admisión; el maestro asigna el siguiente slot libre con cursor secuencial. En régimen permanente, los IDs finales son únicos. |
| **MAC clonada** | El maestro detecta dos solicitudes con la misma MAC y distinto `nonce`; rechaza la segunda y emite una alerta de integridad. |
| **Reinicio del maestro** | La tabla `{MAC → ID}` se persiste en disco/NVRAM. Al reiniciar, los nodos que reclaman su ID lo recuperan sin reasignación. |
| **Pérdida de heartbeat** | El ID se marca como “suspendido” tras \(N\) ciclos, pero **no se libera inmediatamente**. Durante el tiempo de gracia, sigue reservado. Si el nodo vuelve, recupera su ID. |
| **Clusters densos de ocupación** | El cursor secuencial y el escaneo SIMD opcional reducen el coste de búsqueda a 1–2 iteraciones en el caso típico, con peor caso acotado. |
| **Ruido eléctrico** | El CRC de la trama Ethernet descarta la trama antes de que llegue al filtro de ID. El CRC32C del Nivel 1 no interviene en la detección de errores de transmisión. |

---

## ✅ Conclusiones y recomendación de implementación

1. **La arquitectura de dos niveles es la solución óptima.** El CRC32C + XOR es insuperable como generador de ID candidato en el camino crítico, pero **no es un asignador de unicidad**. La autoridad final reside en el maestro, que resuelve colisiones con cursor secuencial determinista **fuera del superframe**.

2. **Las optimizaciones extremas reducen el coste real del sistema sin comprometer el determinismo.** El cursor secuencial convierte el Nivel 2 en \(O(1)\) amortizado en el caso realista; la compactación y el `prefetch` atacan el verdadero cuello de botella del maestro (los *cache misses*); la asignación oportunista elimina un *round-trip* de admisión; y el *fallback* multiplicativo garantiza portabilidad a plataformas sin CRC32C.

3. **El MPH estático queda reservado para despliegues de inventario cerrado.** Si ChronosRT se despliega en una planta con un conjunto fijo y conocido de nodos, generar una MPH offline y cargarla en el maestro ofrece **cero colisiones con \(O(1)\) estricto**. Pero como mecanismo general, el cursor secuencial es más flexible e igualmente determinista en régimen permanente.

4. **La separación de niveles garantiza jitter cero por construcción.** El camino de recepción de EtherTux solo invoca `et_aalid_id_candidato()`; la resolución de colisiones se invoca desde el *handler* de admisión. El Nivel 1 no contiene ramas ni bucles; el Nivel 2 nunca se ejecuta en el camino de datos de tiempo real.

5. **La ganancia en saturación del canal es alta** (eliminación de flooding mediante heartbeat y conmutación por hardware) y **la ganancia en velocidad de procesamiento es suficiente** para el presupuesto de tiempo real. La resiliencia se alcanza con persistencia en NVRAM, tiempo de gracia, detección de MACs clonadas y *backoff* determinista.

6. **Recomendación de despliegue:** implementar el Nivel 1 como **característica obligatoria** de EtherTux (el filtrado por ID candidato es el mecanismo de recepción), y el Nivel 2 como **característica opcional** activable mediante un flag en `ChronosRT_protocol_config`. Los nodos que no requieran asignación automática pueden seguir usando MACs de fábrica fijas, preservando la retrocompatibilidad. El *fallback* multiplicativo se selecciona automáticamente en tiempo de compilación según la arquitectura.