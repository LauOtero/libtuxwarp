# ACELERACIÓN HARDWARE — HAL DE DATAPATH PORTABLE (libtuxwarp)

> Documento de I+D+i que describe **cómo libtuxwarp acelera por hardware en
> cualquier CPU de cualquier arquitectura**, con un único binario por
> arquitectura, independiente de la CPU de compilación.
>
> Complementa a `docs/INFORME TÉCNICO: ACELERACIÓN HARDWARE ARQUITECTURA.md`
> (catálogo de silicio; Parte VI define el contrato de backend aquí aplicado).

---

## 1. Problema y objetivo

El binario de una biblioteca compartida debe funcionar en **toda** la familia de
una arquitectura (por ejemplo, cualquier x86-64 desde SSE2 hasta AVX-512), no
sólo en la CPU donde se compiló.

El modelo tradicional —derivar las extensiones SIMD del host de *build* y
compilar todo el código con ellas— tiene dos fallos graves:

1. **`SIGILL` en destino**: si el host tenía AVX-512 y el destino no, el binario
   muere con instrucción ilegal.
2. **Aceleración perdida**: si el host era débil, el binario no aprovecha la
   aceleración que sí tiene el destino.

**Objetivo:** un **binario base portable** por arquitectura, con **dispatch en
tiempo de ejecución** congelado en `init`, que active la mejor ruta acelerada
*verificada* disponible en la CPU real, y que **degrade** a una referencia
siempre correcta si no hay aceleración.

---

## 2. Principios de diseño

| Principio | Implementación |
|---|---|
| **Portabilidad del binario** | Compilar con la ISA base: x86-64 → SSE2; AArch64 → NEON; RV64 → escalar (GC). Sin `-march` del host. |
| **Aislamiento por ISA** | Cada kernel acelerado vive en su propia función con `__attribute__((target(...)))`; el compilador no emite esas instrucciones fuera de ella. |
| **Dispatch una sola vez** | Tabla de punteros resuelta y **congelada** en `init`. El camino caliente es **1 carga atómica + salto indirecto**. Sin resolución perezosa ni IFUNC en la ruta crítica. |
| **Corrección garantizada** | Toda ruta acelerada se **verifica bit-exacta** contra la referencia *en esta CPU* antes de activarse. Si falla, se descarta (blacklist) permanentemente. |
| **Fallback siempre disponible** | Referencia software (escalar / SWAR / `memcpy`) siempre compilable y cubierta por tests. |
| **Determinismo** | Cero asignaciones, cero locks, cero syscalls en el camino caliente. WCET acotado y documentado. |

---

## 3. Arquitectura de la HAL

La HAL cubre dos familias de operaciones sobre los datos del camino de tiempo
real:

```
include/hardware/hwaccel.h + src/hwaccel/hwaccel.c
    ├── CRC-32/IEEE 802.3   →  crc32_raw() / crc32()        (CRC de la PDU EtherTux)
    ├── CRC-32C (heredado)  →  crc32c_raw() / crc32c()
    ├── GF(2^8)             →  gf8_mul() / gf8_inv()
    └── FEC Reed-Solomon    →  rs_encode() / rs_decode()
        diagnóstico: hwaccel_init() · hwaccel_selftest() · hw_caps() · *_active_backend()

include/simd/simd.h + src/simd/simd.c
    ├── Copia / zerado     →  simd_memcpy() · simd_batch_copy() · simd_batch_zero()
    ├── Hash no cripto     →  simd_hash()   (valor definido por el backend activo)
        diagnóstico: simd_init() · simd_selftest() · simd_backend_name()
```

Ambos módulos aplican **idéntico contrato de backend**.

### 3.1 Contrato de backend (Parte VI.2 del informe)

1. **`caps()`** — capacidad detectada + evidencia (CPUID/XGETBV, `getauxval`,
   `sysctlbyname`, `riscv_hwprobe`).
2. **`selftest()`** — vectores conocidos (KAT); si falla, degrada al fallback.
3. **`wcet_ns()`** — coste **medido** en init (selección del backend más rápido).
4. **Declaración** de alineación, coherencia de caché y seguridad en ISR.
5. **Fallback** escalar/SWAR siempre compilable.

### 3.2 Modelo de dispatch (replicado en `hwaccel.c` y `simd.c`)

```c
/* Puntero atómico alineado a línea de caché: evita el falso compartido entre núcleos. */
static SIMD_ALIGNED(64) _Atomic(fn_t) s_op_fn;
static pthread_once_t s_once = PTHREAD_ONCE_INIT;

static inline void ensure_init(void) {
    if (__builtin_expect(atomic_load_explicit(&s_op_fn, memory_order_acquire) == NULL, 0))
        init_slow();          /* pthread_once: sondeo + verificación + selección */
}

void op(...) {                /* camino caliente */
    fn_t fn = atomic_load_explicit(&s_op_fn, memory_order_acquire);
    if (__builtin_expect(fn == NULL, 0)) { init_slow(); fn = atomic_load_explicit(...); }
    fn(...);                  /* 1 salto indirecto, rama predicha */
}
```

Tabla de candidatos por operación (nombre, puntero, `ok`):

```c
static crc_backend_entry_t s_crc_backends[] = { { "portable", ... }, { "sse42", ... }, ... };
```

Flujo de `init`:

1. **Fase 1 — estado mínimo correcto**: se publica la referencia `portable`.
   Un lector concurrente ve la ruta lenta pero **exacta**; nunca se bloquea.
2. **Fase 2 — candidatos por ISA**: para cada candidato disponible se ejecuta
   la **verificación bit-exacta**; sólo los que aprueban quedan `ok = true`.
3. **Selección medida**: entre los verificados se mide y se elige el más barato.
4. **Publicación `release`** del puntero y del nombre; tabla **congelada**.

> La verificación incluye detección de **desbordamiento de destino** (no basta
> con acertar el valor: escribir fuera de rango descarta el backend).

---

## 4. Detección por arquitectura

### 4.1 x86-64

Se exige que **el SO** haya habilitado el guardado de YMM/ZMM (`OSXSAVE` +
`XGETBV`); sin ello, usar esas instrucciones provocaría `#UD`/`SIGILL`.

```c
__cpuid(1, ...);                 /* OSXSAVE (ECX[27]), AVX (ECX[28]) */
xcr0 = xgetbv(0);                /* YMM = bits 0x06 ; ZMM = bits 0xE6      */
__cpuid_count(7, 0, ...);        /* AVX2 (EBX[5]), AVX512F (EBX[16])        */
/* nivel: 0 = sólo SSE2 (línea base); 2 = AVX2; 5 = AVX-512F */
```

### 4.2 AArch64 (Linux y Apple Silicon)

NEON es **obligatorio** en ARMv8-A ⇒ es línea base. La instrucción CRC IEEE
(`crc32b/h/w/x`), `PMULL`/`PMULL2` y las extensiones cripto se detectan por
`getauxval(AT_HWCAP/AT_HWCAP2)` en Linux y `sysctlbyname` en Darwin.

### 4.3 RISC-V 64

No existe instrucción escalar de CRC. La ruta acelerada es carry-less multiply:

| Extensión | Instrucciones | Uso |
|---|---|---|
| `Zbc`  | `clmul`/`clmulh`/`clmulr` | plegado CRC escalar |
| `Zbkb` | `brev8` | reflexión de bits sin tabla |
| `Zvbc` | `vclmul`/`vclmulh` | plegado CRC vectorial (RVV) |

Detección en Linux 6.4+ vía `riscv_hwprobe` (syscall), con respaldo por el campo
`isa` de `/proc/cpuinfo`. La reflexión dura y el plegado se validan contra el KAT
`crc32("123456789") = 0xCBF43926`.

---

## 5. Matriz de backends compilados

| Operación | x86-64 | AArch64 | RV64 | Portable (fallback) |
|---|---|---|---|---|
| **CRC-32/IEEE** | `pclmul`, `vpclmul` (PCLMULQDQ/VPCLMULQDQ), `avx2-sw16`, `sw16`, `slice-by-8` | `armv8-crc` (`crc32*`), `pmull`, `neon-sw16` | `rv-zbc` (`Zbc`) | `slice-by-8` |
| **CRC-32C** | SSE4.2 `crc32`, PCLMULQDQ, VPCLMULQDQ, AVX2 | ARMv8 `crc32c*`, PMULL, NEON | `Zbc` | slice-by-16 |
| **GF(2^8)** | AVX-512BW / AVX2 `pshufb` | NEON `tbl` | escalar | tabla 256 B |
| **Copia / zerado** | AVX-512F, AVX2, SSE2 | NEON | escalar | `memcpy`/`memset` |
| **Hash no cripto** | AVX2 (8 lanes) | NEON (4 lanes) | escalar | `simd_hash_fallback` |

### 5.1 Selección por longitud (crossover del CRC-32/IEEE)

El CRC de la PDU no se sirve con una sola ruta «mejor global»: se despacha por
**longitud**. En `init`, cada candidato se mide en tres regímenes ancla
(cabecera **26 B**, trama mínima **60 B** y carga grande) y se publican hasta
**dos umbrales congelados** que separan tres bandas.

- Cada arquitectura aporta su **propio juego de candidatos**: todos se
  verifican bit-exactos *en esa CPU* antes de medirse, así que el ganador se
  elige para el silicio real, no para el de compilación.
- El ganador de cada régimen se decide con **histéresis del 5 %**: sólo se
  cambia la ruta si otra la bate por ≥ 5 %, de modo que dos arranques eligen
  **la misma ruta** (determinismo).
- El **ancla** de cada banda es una longitud real del cable, y un umbral nunca
  cae en o por debajo de su ancla. Con ello los backends de bloque de 16 B
  —cuya cola byte-a-byte degrada las longitudes **≡ 8 (mod 16)**— no arrastran
  la trama mínima (60 B) a una ruta peor.
- Cuando una banda se **pliega** (dos rutas empatan, o la superior nunca llega
  a ganar), el despacho queda con una o dos bandas. En AArch64, donde la
  instrucción CRC IEEE de ARMv8-A gana a toda longitud, el despacho se
  desactiva y queda **ruta única**.

En el host de referencia (AMD Zen 2) el resultado es
`corta = media = slice-by-8`, `grande = pclmul`, umbrales **0 / 64 B**.

---

## 6. Integración en el proyecto (rutas calientes)

La aceleración se engancha donde está el coste real del datapath de tiempo real:

| Ruta | Archivo | Qué usa |
|---|---|---|
| Construcción de la PDU EtherTux + CRC | `src/protocols/ethertux/et_frame.c` | `simd_memcpy`, `crc32_raw` |
| RX esclavo EtherTux (payload) | `src/protocols/ethertux/et_slave.c` | `simd_memcpy` |
| RX maestro EtherTux (payload) | `src/protocols/ethertux/et_master.c` | `simd_memcpy` |
| Agregación de flujos | `src/protocols/ethertux/et_flowagg.c` | `simd_memcpy` |
| Ensamblado de trama y anillos AF_PACKET / XDP | `src/protocols/ethertux/et_socket.c` | `simd_memcpy` |
| Datagrama EtherCAT + imagen de proceso (PDO) | `src/protocols/ethercat/ec_frame.c`, `ec_master.c` | `simd_memcpy`, `simd_batch_zero` |
| Transporte EtherCAT → aplicación | `src/transport/transport_ethercat.c` | `simd_memcpy` |
| CRC de la PDU (cabecera + payload) | `src/protocols/ethertux/et_frame.c`, `et_aalid.c` | `crc32_raw` |

> Criterio: se vectoriza donde el tamaño es **variable y grande** (payloads,
> imágenes de proceso, anillos). Las copias de tamaño fijo y diminuto (MAC de
> 6 B, direcciones de 4 B) permanecen en `memcpy` para no pagar el salto
> indirecto.

---

## 7. Configuración de compilación

| Opción CMake | Efecto |
|---|---|
| `USE_SIMD=ON` (def.) | Define `SIMD_ENABLED` → habilita la capa de dispatch runtime de `simd.c`. Con `OFF`, todo cae a `portable`. |
| `USE_HUGEPAGES` | `HUGEPAGES_ENABLED` (memoria, no ISA). |
| `ENABLE_NATIVE` | Opcional: añade `-march=native`. **Desaconsejado para distribuir**; rompe la portabilidad del binario. |

En la HAL, `TUXWARP_HWACCEL_MINIMAL=1` restringe `init` a `cpuid`/`getauxval`
(cero lecturas de `sysfs`/`proc`), para CI en contenedores.

**Nunca** se aplican `-mavx2`/`-mavx512f` a todo el objetivo: eso ataría la `.so`
a la CPU del *build*.

---

## 8. Determinismo, WCET y concurrencia

- **Camino caliente**: 1 carga atómica `acquire` + rama predicha + salto
  indirecto. Sin bloqueos, sin asignación dinámica, sin I/O.
- **Init**: única fase bloqueante (`pthread_once`); idempotente y *thread-safe*.
  Publicación con `memory_order_release`; los lectores nunca ven estado parcial.
- **Selección por longitud**: el CRC-32/IEEE no usa una sola ruta; despacha por
  bandas con umbrales medidos en `init` e **inmutables** tras él. La histéresis
  del 5 % garantiza que dos arranques fijen la misma ruta (determinismo).
- **WCET**: crece `O(n / ancho_vector)` para copia/zerado y `O(n / bloque)` para
  CRC plegado; las colas (resto no múltiplo del vector) acotan a un número fijo
  de elementos.
- **Alineación**: los búferes de verificación y medida están alineados a 64 B; los
  kernels de copia usan cargas/almacenes **no alineados** (`loadu`/`storeu`), por
  lo que funcionan con cualquier dirección.

---

## 9. Verificación (I+D+i)

1. **KAT** (Parte VI.3): `CRC-32 IEEE("123456789") = 0xCBF43926`,
   `CRC-32C = 0xE3069283`, etc.
2. **Verificación bit-exacta en init** de cada kernel de copia/zerado, con
   detección de desbordamiento, sobre longitudes `{0,1,3,7,8,15,16,17,31,32,33,
   63,64,65,127,128,129,255,256,257,511,512}`.
3. **`*_selftest()`** re-verifica en caliente y degrada a `portable` si algo falla.
4. **Tests de la biblioteca**: `ctest` (11 suites, incluida `test_hwaccel`).
5. **Compilación limpia** bajo `-Wall -Wextra -Werror -Wpedantic` en cada
   arquitectura objetivo.

---

## 10. Build multi-arquitectura

```bash
./build-all.sh --all          # linux-x86_64, linux-arm64, linux-riscv64,
                              # apple-x86_64, apple-arm64 (según toolchains)
./build-all.sh --headers-only # sólo refresca sdk/include/<arch>/
```

Cada build produce `sdk/lib/<arch>/libtuxwarp.so` y copia la API pública a
`sdk/include/<arch>/`. La estructura del SDK es la interfaz C-ÁBI estable para
consumidores externos (Mojo FFI, Python, plugins KPLUG, Node.js/TypeScript).

---

## 11. Resumen

- **Un binario por arquitectura** sirve a cualquier CPU de esa arquitectura.
- La mejor ruta **verificada** se elige **una vez**, en `init`, y se congela.
- **Corrección garantizada**: se verifica bit-exacto; si falla, se degrada a la
  referencia portable.
- **Determinista**: el camino caliente es una carga atómica + salto.
- El mismo contrato se aplica a **CRC/GF/FEC** (`hwaccel`) y a **copia/zerado/hash**
  (`simd`), integrados en el datapath de tiempo real de EtherTux y EtherCAT.
