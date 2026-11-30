# INFORME TÉCNICO: ACELERACIÓN HARDWARE POR ARQUITECTURA
### Catálogo de aceleradores de silicio, propósito, acceso desde C y requisitos de compilación
**Ámbito:** x86‑64 · ARM64 (Linux) · Apple Silicon · RISC‑V 64 · MCU del conjunto objetivo
**Horizonte de producto:** 2016–2026 · **Fecha:** 2026‑11‑21 · **Destinatario:** Laure Otero

---

## 0. ALCANCE Y POLÍTICA DE DATOS

**Arquitecturas de aplicación incluidas:** x86‑64 (PC, mini‑PC, servidor, Apple Intel), AArch64 sobre Linux (SBC, mini‑PC, servidor), Apple Silicon sobre macOS, RV64 sobre Linux (SBC y PC).

**MCU incluidas (conjunto objetivo ya soportado):** RP2040, RP2350, STM32 (F0/F1/F2/F3/F4/F7/G0/G4/H7/L4), SAM3X8E, SAMD21, SAMD51/SAME5x, SAME70/S70/V7x, LPC176x, HC32F460, AVR ATmega, PRU‑ICSS, proceso MCU sobre host Linux.

**Política de contenido:** se documentan únicamente bloques e instrucciones presentes en documentación primaria pública (manuales de arquitectura, TRM/RM de fabricante, especificaciones de extensión, ACLE). Las capacidades que dependen del SKU, de la revisión de silicio o del sistema operativo se expresan como **capacidad condicionada**, con el método exacto de comprobación en la Parte VI. No se documentan bloques sin fuente primaria.

**Enfoques transversales aplicados en todo el informe:**

| Eje | Definición operativa |
|---|---|
| **Tiempo real determinista** | Presupuesto temporal acotado, medido en el peor caso, con mitigación explícita de la incertidumbre de caché y de planificación |
| **Resiliencia absoluta** | Tolerancia a fallos de silicio (soft errors, envejecimiento), a ataques de canal lateral y a desvíos de flujo de control |
| **Ultra alto rendimiento** | Explotación del máximo ancho y profundidad de cómputo disponible en cada arquitectura |
| **Optimización extrema** | Eliminación sistemática de epílogos, ramas impredecibles, resoluciones perezosas y accesos no alineados |

**Clasificación de coste empleada en todo el informe:**

| Categoría | Definición | Impacto en CPU |
|---|---|---|
| **Instrucción** | La operación se ejecuta en el pipeline | Menos ciclos, ocupa emisión |
| **Coprocesador síncrono** | Unidad acoplada, la CPU espera resultado | Ocupa emisión, libera ALU |
| **Motor autónomo** | Periférico con DMA propio | Cero ciclos salvo configuración |
| **Lógica programable** | Coprocesador de E/S con programa propio | Cero ciclos, determinismo de ciclo |
| **Sistema de eventos** | Enlace periférico→periférico | Cero ciclos, sin interrupciones |

---

# ÍNDICE POR ARQUITECTURA

| Parte | Arquitectura | Contenido |
|---|---|---|
| **I** | **x86‑64** | Niveles base · ISA completa · CRC · cripto/hash · bitmanip · AVX‑512/AMX/AVX10 · movimiento de datos · DSA/IAA/QAT · detección · flags · determinismo · resiliencia |
| **II** | **ARM64 / AArch64 (Linux)** | Niveles · FEAT_* · CRC · cripto · NEON/DotProd/I8MM/BF16 · SVE/SVE2 · SME/SME2 · atómicos/MOPS/CSSC · MPAM · mapa de SBC y servidor · detección · flags |
| **III** | **Apple Silicon (macOS)** | Features por generación · AMX/SME/ANE/GPU/media/Secure Enclave · sysctl · flags y límites |
| **IV** | **RISC‑V 64 (Linux)** | Perfiles RVA · bitmanip y CRC · cripto escalar/vectorial · RVV 1.0 · RVV 0.7.1 · mapa de silicio · hwprobe · WCET multicore · flags |
| **V** | **MCU del conjunto objetivo** | V.1 RP2040 · V.2 RP2350 · V.3 STM32 · V.4 Microchip SAM · V.5 LPC176x · V.6 HC32F460 · V.7 AVR · V.8 PRU · V.9 Host Linux · V.10 Lockstep y ECC |
| **VI** | **Capa común de ingeniería** | Matriz funcional transversal · HAL y dispatch · KAT y validación automatizada · determinismo, WCET, caché y energía · resiliencia · optimización extrema |
| **VII** | **Referencias** | Fuentes primarias con enlace, agrupadas por arquitectura |

---

# PARTE I — ARQUITECTURA x86‑64

## I.1 Niveles base y microarquitecturas de referencia

x86‑64 garantiza **SSE2** como línea base. Los niveles de microarquitectura (`x86-64-v2/v3/v4`) son la forma correcta de fijar un objetivo portable sin depender de `-march=native`.

| Nivel | Instrucciones añadidas | Uso industrial |
|---|---|---|
| **v1** | SSE2 | Binario universal |
| **v2** | CMPXCHG16B, LAHF/SAHF, POPCNT, SSE3, SSSE3, SSE4.1, **SSE4.2 (CRC32)** | Base mínima recomendable: habilita CRC‑32C hardware |
| **v3** | AVX, AVX2, BMI1, BMI2, F16C, FMA, LZCNT, MOVBE, OSXSAVE | PC y mini‑PC modernos |
| **v4** | AVX‑512F/BW/CD/DQ/VL | Servidor y estaciones de trabajo |

| Microarquitectura | Aportación relevante para aceleración |
|---|---|
| Intel Skylake‑SP / Cascade Lake (2017–2019) | AVX‑512F/BW/DQ/VL/CD; Cascade Lake añade **VNNI** |
| Intel Ice Lake / Tiger Lake (2019–2020) | **VBMI, VBMI2, VPOPCNTDQ, BITALG, GFNI, VAES, VPCLMULQDQ, SHA‑NI, FSRM** |
| Intel Alder / Raptor Lake (2021–2023) | Híbrido P+E; **AVX‑VNNI**; AVX‑512 no expuesto |
| Intel Sapphire / Emerald Rapids (2023–2024) | **AMX‑TILE/INT8/BF16**, **AVX‑512 FP16**, aceleradores DSA/IAA/QAT/DLB |
| Intel Granite Rapids / Sierra Forest (2024–2025) | AMX ampliado; en Sierra Forest, **AVX‑IFMA / AVX‑VNNI‑INT8 / AVX‑NE‑CONVERT**; **Xeon 6 con AMX por P‑core y Media Transcode Accelerator** |
| Intel Core Ultra (Meteor→Arrow→Lunar→Panther Lake) | AVX2/AVX‑VNNI, cripto, **NPU integrada** |
| Intel Atom x6000 / N‑series (Gracemont) | AVX2, AVX‑VNNI, SHA‑NI; sin AVX‑512 |
| AMD Zen 2 (2019) | SHA‑NI |
| AMD Zen 3 (2020) | **VAES, VPCLMULQDQ, GFNI** |
| AMD Zen 4 (2022) | **AVX‑512 completo** (ejecución en dos pasos de 256 b), VNNI, BF16 |
| AMD Zen 5 (2024) | **Datapath AVX‑512 nativo de 512 b**, AVX‑512 FP16 |

**Extensiones de publicación reciente:** Intel mantiene en su manual público de extensiones las definiciones de **AVX10** (convergencia de anchos vectoriales, con **AVX10.2** publicado en 2024‑2025), **APX** (registro general extendido) e instrucciones **SHA512, SM3 y SM4**. Su presencia efectiva se comprueba por CPUID en la máquina objetivo antes de habilitar la ruta compilada.

## I.2 Catálogo ISA: extensión, propósito y acceso

| Extensión | Propósito técnico | Intrínsecos representativos | Flag |
|---|---|---|---|
| **SSE4.2 CRC32** | **CRC‑32C (Castagnoli)** para iSCSI, sistemas de ficheros, almacenamiento, bases de datos | `_mm_crc32_u8/16/32/64` | `-msse4.2` / `-mcrc32` |
| **PCLMULQDQ** | Multiplicación sin acarreo: **CRC‑32 IEEE por folding**, GHASH/GCM, códigos correctores | `_mm_clmulepi64_si128` | `-mpclmul` |
| **AES‑NI** | Rondas AES y expansión de clave en silicio | `_mm_aesenc_si128`, `_mm_aesdec_si128`, `_mm_aesimc_si128`, `_mm_aeskeygenassist_si128` | `-maes` |
| **SHA‑NI** | **SHA‑1 y SHA‑256** por instrucción | `_mm_sha256rnds2_epu32`, `_mm_sha256msg1_epu32`, `_mm_sha1rnds4_epu32` | `-msha` |
| **VAES / VPCLMULQDQ** | AES y CLMUL sobre 2/4 bloques simultáneos | `_mm256_aesenc_epi128`, `_mm256_clmulepi64_epi128` | `-mvaes -mvpclmulqdq` + AVX |
| **GFNI** | Transformaciones afines en GF(2⁸): SM4, matrices de bits, coding | `_mm_gf2p8affine_epi64_epi8` | `-mgfni` |
| **POPCNT / LZCNT / TZCNT** | Conteo de bits, índices de primer/último bit | `__popcnt64`, `_lzcnt_u64`, `_tzcnt_u64` | `-mpopcnt -mlzcnt -mbmi` |
| **BMI1** | `ANDN`, `BEXTR`, `BLSI`, `BLSMSK`, `BLSR` sobre enteros | `_blsr_u64`, `_andn_u64` | `-mbmi` |
| **BMI2** | **`PDEP`/`PEXT`** (deposit/extract de bits), `MULX`, desplazamientos sin flags | `_pdep_u64`, `_pext_u64`, `_shlx_u64` | `-mbmi2` |
| **ADX** | Doble cadena de acarreo para aritmética multiprecisión | `_addcarryx_u64`, `_subborrow_u64` | `-madx` |
| **F16C / FMA** | Conversión FP16↔FP32; multiplicación‑acumulación fusionada | `_mm256_fmadd_ps`, `_mm256_cvtph_ps` | `-mf16c -mfma` |
| **MOVBE** | Carga/almacén con inversión de endianness | `_load_be32` / generación automática | `-mmovbe` |
| **RDRAND / RDSEED** | DRBG hardware / fuente de entropía acondicionada | `_rdrand64_step`, `_rdseed64_step` | `-mrdrnd -mrdseed` |
| **AVX / AVX2** | SIMD 256 b entero y flotante, gathers, permutes, desplazamientos variables | `_mm256_add_epi32`, `_mm256_cmpeq_epi8`, `_mm256_movemask_epi8` | `-mavx2` |
| **AVX‑512 F/BW/DQ/VL** | SIMD 512 b, máscaras `k`, **`VPTERNLOGD`** (función booleana arbitraria de 3 entradas) | `_mm512_ternarylogic_epi32`, `_mm512_mask_*` | `-mavx512f -mavx512bw …` |
| **AVX‑512 VBMI / VBMI2** | `VPERMB`, **`VPCOMPRESSB/VPVPANDB`**, desplazamientos dobles variables | `_mm512_mask_compressstoreu_epi8` | `-mavx512vbmi -mavx512vbmi2` |
| **AVX‑512 VPOPCNTDQ / BITALG** | **Popcount vectorial** de 32/64 b y de bytes/words | `_mm512_popcnt_epi64`, `_mm512_popcnt_epi8` | `-mavx512vpopcntdq -mavx512bitalg` |
| **AVX‑512 VNNI** | Producto‑acumulación INT8/INT16 en una instrucción | `_mm512_dpbusd_epi32` | `-mavx512vnni` |
| **AVX‑VNNI** | VNNI sin AVX‑512 (aplicable en híbridos y Atom) | `_mm256_dpbusd_epi32` | `-mavxvnni` |
| **AVX‑512 FP16** | Aritmética FP16 vectorial completa | `_mm512_fmadd_ph` | `-mavx512fp16` |
| **AVX‑IFMA / AVX‑NE‑CONVERT** | FMA entera de 52 b para bignum; conversiones BF16/FP16 | `_mm256_madd52lo_epu64` | `-mavxifma -mavxneconvert` |
| **AMX‑TILE / INT8 / BF16** | Tiles de hasta 8 KB, producto matricial acumulado | `_tile_loadd`, `_tile_dpbssd`, `_tile_dpbf16ps` | `-mamx-tile -mamx-int8 -mamx-bf16` |
| **ERMS / FSRM** | `REP MOVSB/STOSB` acelerado en microcódigo | Lo emplea `memcpy`/`memset` de la libc | (automático) |
| **CLFLUSHOPT / CLWB** | Escritura y limpieza selectiva de líneas de caché | `_mm_clwb`, `_mm_clflushopt` | `-mclwb -mclflushopt` |
| **MOVDIRI / MOVDIR64B** | Escrituras directas de 4 B y 64 B sin asignación de caché | `_directstoreu_u32`, `_movdir64b` | `-mmovdiri -mmovdir64b` |
| **WAITPKG** | Espera de bajo consumo con deadline (`UMWAIT`/`TPAUSE`) | `_umwait`, `_tpause` | `-mwaitpkg` |
| **SERIALIZE** | Serialización del pipeline sin `LFENCE` | `_serialize` | `-mserialize` |
| **CET (IBT + Shadow Stack)** | Endurecimiento frente a ROP/JOP | Generado por el compilador | `-fcf-protection=full` |

## I.3 CRC y checksum: la distinción operativa crítica

**La instrucción `CRC32` de SSE4.2 implementa CRC‑32C (Castagnoli, polinomio 0x1EDC6F41, forma reflejada 0x82F63B78).** Para CRC‑32 IEEE 802.3 (zlib, Ethernet, PNG) la vía acelerada en x86 es el **folding con `PCLMULQDQ`**, que reduce bloques de 16/32/64 bytes mediante multiplicación sin acarreo y reducción modular.

```c
/* CRC-32C hardware. Convención: seed y complemento finales los aporta el llamador. */
#include <nmmintrin.h>
static inline uint32_t crc32c_hw(uint32_t crc, const void *buf, size_t n)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint64_t c = crc;
    while (n >= 8) { uint64_t w; __builtin_memcpy(&w, p, 8); c = _mm_crc32_u64(c, w); p += 8; n -= 8; }
    if (n >= 4) { uint32_t w; __builtin_memcpy(&w, p, 4); c = _mm_crc32_u32((uint32_t)c, w); p += 4; n -= 4; }
    if (n >= 2) { uint16_t w; __builtin_memcpy(&w, p, 2); c = _mm_crc32_u16((uint32_t)c, w); p += 2; n -= 2; }
    if (n)      { c = _mm_crc32_u8((uint32_t)c, *p); }
    return (uint32_t)c;
}
```

**Rutas de aceleración disponibles:**

| Necesidad | Ruta x86 | Comentario |
|---|---|---|
| CRC‑32C | `CRC32` (SSE4.2) | 3 B/ciclo en la práctica; base v2 |
| CRC‑32 IEEE | Folding `PCLMULQDQ` | Escala a varios bytes/ciclo con VPCLMULQDQ |
| CRC‑64 (NVMe/otros) | Folding `PCLMULQDQ` | Mismo esquema, polinomio distinto |
| Checksum IP | Suma con SIMD + pliegue de acarreo | `PSADBW`/`PADDQ` + reducción |
| CRC sobre flujo copiado | **Intel DSA** | Motor autónomo, cero ciclos de CPU (throughput, no latencia) |

## I.4 Cripto y hash

| Operación | Ruta hardware | Notas de implementación |
|---|---|---|
| AES ECB/CBC/CTR/XTS | AES‑NI (`AESENC`/`AESENCLAST` + `PXOR`) | CBC encadenado es serie; CTR/XTS paralelizan |
| AES multi‑bloque | **VAES** (AVX2/AVX‑512) | 2–4 bloques por instrucción |
| GHASH / GCM | `PCLMULQDQ` → **VPCLMULQDQ** | Reducción de Karatsuba + agregación |
| SHA‑1 / SHA‑256 | **SHA‑NI** | SHA‑NI no cubre SHA‑512 |
| SHA‑512 | AVX2/AVX‑512 (software vectorizado) o instrucciones SHA512 donde estén enumeradas por CPUID | Comprobar disponibilidad |
| SM4 | GFNI (implementación por campos) o instrucciones SM4 donde existan | — |
| RSA/ECC software | **ADX + BMI2 + MULX** | Cadenas de acarreo dobles |
| Entropía | RDSEED → RDRAND | Sembrado de DRBG propio |

```c
/* Una ronda AES de bloque (AES-NI). Clave expandida previamente. */
#include <wmmintrin.h>
static inline __m128i aes_encrypt_block(__m128i blk, const __m128i *rk, int rounds)
{
    blk = _mm_xor_si128(blk, rk[0]);
    for (int i = 1; i < rounds; ++i) blk = _mm_aesenc_si128(blk, rk[i]);
    return _mm_aesenclast_si128(blk, rk[rounds]);
}
```

**Disponibilidad de SHA‑NI:** Intel Atom (Goldmont en adelante) y Core a partir de Ice Lake; AMD a partir de Zen 2. Confirmar con `sha_ni` en `/proc/cpuinfo` o `__builtin_cpu_supports("sha")`.

**Nota de resiliencia criptográfica:** AES‑NI, SHA‑NI y PCLMULQDQ tienen **latencia fija por diseño**, lo que los hace adecuados para implementaciones resistentes a ataques de canal lateral por temporización. La debilidad proviene del **software** (tablas de búsqueda dependientes de secretos), no del silicio.

## I.5 Bitmanip y aritmética entera

Aplicaciones directas de BMI1/BMI2 en código de sistemas:

- **`PEXT`/`PDEP`**: compresión y expansión de campos de bits, decodificación de tramas, índices Morton, tablas de ajedrez, empaquetado de muestras.
- **`BLSR`/`BLSMSK`/`BLSI`**: iteración sobre conjuntos de bits (`x &= x-1`) en un solo op.
- **`SHLX`/`SHRX`/`SARX`**: desplazamientos sin modificar flags → mejor encadenamiento en bucles y **tiempo más uniforme**.
- **`TZCNT`/`POPCNT`**: asignadores, bitmaps, colas de prioridad, filtros de Bloom.

## I.6 Vectorial avanzado: AVX‑512, AMX y AVX10

Capacidades de AVX‑512 con valor no evidente:

| Capacidad | Instrucción | Aplicación |
|---|---|---|
| Lógica arbitraria de 3 entradas | `VPTERNLOGD/B` | Fusión de máscaras, cripto, blending en 1 instrucción |
| Compresión/expansión de flujo | `VPCOMPRESSB/D`, `VPEXPANDB/D` | Filtrado sin ramas, parseo, columnas |
| Permutación a nivel de byte | `VPERMB`, `VPERMI2B` | Tablas de codificación, shuffles arbitrarios |
| Popcount vectorial | `VPOPCNTQ/B` | Similitud, bitmaps, ML binario |
| Predicación completa | Registros `k0–k7` | Bucles **sin epílogo escalar** (clave para WCET) |
| Dot‑product INT8 | `VPDPBUSD` | Inferencia cuantizada |

**AMX (Xeon Scalable de 4ª generación en adelante):** tiles bidimensionales con producto matricial acumulado (`TDPBSSD`, `TDPBF16PS`). Ofrece hasta **13.7× de ganancia en GEMM BF16** frente a AVX‑512 BF16 en el mismo núcleo. Requiere **habilitación explícita del estado extendido por el sistema operativo** (`arch_prctl(ARCH_REQ_XCOMP_PERM, XFEATURE_XTILEDATA)` en Linux) antes de ejecutar `TILELOADD`. Sin ese permiso, la instrucción genera excepción. Las instrucciones AMX son **síncronas** en el flujo de instrucciones y la memoria que cargan/almacenan es coherente con el host; el estado se gestiona por `XSAVE`. En sistemas con requisitos de determinismo, debe fijarse afinidad y aislar los tiles.

**AVX10 (convergencia):** define un conjunto base de 256 b y extensiones de 512 b opcionales, con un modelo de detección unificado. **AVX10.2** añade instrucciones de transcendental, gather/scatter mejorados y nuevas conversiones. Su objetivo es **reducir la fragmentación** entre SKUs con y sin AVX‑512, lo que simplifica el multiversionado.

## I.7 Movimiento de datos, caché y persistencia

| Mecanismo | Efecto |
|---|---|
| **ERMS/FSRM** | `memcpy`/`memset` óptimos para bloques medianos y grandes sin escribir SIMD |
| **Non‑temporal stores** (`MOVNTDQ`, `MOVNTI`) | Escritura sin contaminar caché en streams grandes |
| **CLWB / CLFLUSHOPT** | Control fino de persistencia y de coherencia con DMA |
| **MOVDIR64B** | Envío atómico de 64 B a un portal MMIO (base del envío de descriptores) |
| **PREFETCHW / PREFETCHT0** | Prefetch de datos y de líneas para escritura |
| **CAT (Cache Allocation Technology)** | Particiona el LLC por clase de servicio. Reduce el jitter entre núcleos al aislar el dominio de tiempo real |

**CAT (Intel Resource Director Technology):** permite asignar **way‑partitions** del LLC a clases de servicio mediante los MSR `IA32_L3_MASK_n`. Combinado con `resctrl` en Linux, es el mecanismo estándar para **eliminar la interferencia de caché** entre tareas de tiempo real y tareas de fondo en servidores Xeon y Core modernos. En estaciones de trabajo, requiere soporte de firmware y de la placa.

## I.8 Aceleradores de plataforma (fuera del ISA)

| Acelerador | Plataforma | Funciones | Vía de acceso |
|---|---|---|---|
| **Intel DSA** | Xeon SPR/EMR/GNR | memcpy, memmove, fill, compare, dualcast, **generación/verificación CRC32**, DIF | Descriptores de 64 B enviados con `ENQCMD` a un portal MMIO; **la configuración de colas requiere el driver `idxd`** |
| **Intel IAA (IAX)** | Xeon SPR+ | Compresión/descompresión deflate; filtros, scan, extract, expand | Igual modelo de descriptores; driver kernel |
| **Intel QAT** | Xeon y chipsets asociados | Deflate; AES‑GCM/CCM; RSA/ECC/ECDSA | Driver + capa de usuario |
| **Intel DLB** | Xeon SPR+ | Gestión de colas y reparto de carga entre cores | Driver |
| **Intel NPU** | Core Ultra | Inferencia INT8/FP16 | Runtime de NPU (no C puro) |
| **AMD CCP / PSP** | Ryzen / EPYC | AES/SHA/RSA/ECC/TRNG | Driver `ccp` |
| **AMD SEV‑SNP** | EPYC | Cifrado de memoria de invitado en el controlador | Firmware + hipervisor |

**Regla de arquitectura:** estos bloques son **motores autónomos reales** (cero ciclos de CPU durante la operación), pero **no forman parte de una capa portable sin dependencias**. Deben quedar tras una interfaz opcional, nunca en el camino crítico. **DSA y QAT son aceleradores de throughput, no de latencia:** su contención interna puede generar jitter, y QAT **regresa la latencia** en operaciones de bloque corto (short bios). Deben confinarse a tareas de fondo.

## I.9 Detección en tiempo de ejecución

```c
#include <stdio.h>
#if defined(__x86_64__)
static void probe_x86(void)
{
    __builtin_cpu_init();
    const char *f[] = {"sse4.2","pclmul","aes","sha","avx2","bmi2","adx",
                       "avx512f","avx512bw","avx512vbmi","avx512vbmi2",
                       "avx512vpopcntdq","avx512bitalg","avx512vnni",
                       "gfni","vaes","vpclmulqdq","avx512fp16"};
    for (unsigned i = 0; i < sizeof f / sizeof *f; ++i)
        printf("%-16s %d\n", f[i], __builtin_cpu_supports(f[i]));
}
#endif
```

**Requisito imprescindible:** antes de usar AVX‑512 hay que verificar que el sistema operativo ha habilitado el estado ZMM y `opmask` mediante `XGETBV` (XCR0). `__builtin_cpu_supports` ya integra esa comprobación; con CPUID manual debe hacerse explícitamente.

**Nombres de flags en Linux (`/proc/cpuinfo`):** `sse4_2`, `pclmulqdq`, `aes`, `sha_ni`, `avx2`, `bmi1`, `bmi2`, `adx`, `avx512f`, `avx512bw`, `avx512vbmi`, `avx512vbmi2`, `avx512_vpopcntdq`, `avx512_bitalg`, `avx512_vnni`, `avx_vnni`, `gfni`, `vaes`, `vpclmulqdq`, `avx512_fp16`, `amx_tile`, `amx_int8`, `amx_bf16`, `erms`, `fsrm`, `clwb`, `movdiri`, `movdir64b`, `waitpkg`, `serialize`.

## I.10 Compilación y multiversionado

| Objetivo | Flags |
|---|---|
| Base con CRC‑32C | `-march=x86-64-v2` |
| PC/mini‑PC moderno | `-march=x86-64-v3` |
| Servidor AVX‑512 | `-march=x86-64-v4` |
| Sapphire Rapids | `-march=sapphirerapids` |
| Granite Rapids | `-march=graniterapids` |
| Zen 4 / Zen 5 | `-march=znver4` / `-march=znver5` |
| Apple Intel (portable) | `-march=x86-64-v3` |
| Habilitación puntual | `-mcrc32 -mpclmul -maes -msha -mbmi2 -mvaes -mgfni` |
| Endurecimiento | `-fcf-protection=full` |

```c
/* Multiversionado con resolución en init: determinista, sin IFUNC perezoso. */
__attribute__((target("avx2")))     static uint32_t crc_avx2(const void*, size_t);
__attribute__((target("sse4.2")))   static uint32_t crc_sse42(const void*, size_t);
static uint32_t crc_sw(const void*, size_t);
static uint32_t (*g_crc)(const void*, size_t) = crc_sw;

void hal_init(void) {
    __builtin_cpu_init();
    if (__builtin_cpu_supports("avx2"))       g_crc = crc_avx2;
    else if (__builtin_cpu_supports("sse4.2"))g_crc = crc_sse42;
}
```

**Regla de optimización extrema:** el multiversionado debe resolverse **una sola vez en `init`**, nunca con IFUNC perezoso ni con `__builtin_cpu_supports` en caliente. Una resolución perezosa en el primer uso introduce un **jitter de primer acceso** inaceptable en tiempo real.

## I.11 Determinismo, energía y resiliencia en x86

- **Frecuencia y AVX‑512:** Skylake‑SP/Cascade Lake aplican licencias de frecuencia que reducen el reloj durante código de 512 b intenso. Ice Lake en adelante atenúa el efecto. **Zen 4 ejecuta 512 b en dos pasos de 256 b; Zen 5 dispone de datapath nativo.** Medir frecuencia efectiva, no nominal. En tiempo real, fijar el governor en `performance` y validar el P‑state.
- **Híbridos P+E:** el conjunto de instrucciones común es el del core menos capaz; **fijar afinidad antes de seleccionar la ruta SIMD**.
- **Latencia de memoria:** `CLWB`/`MOVNT*` evitan la contaminación de caché en streams; `WAITPKG` reduce consumo en esperas activas.
- **Afinidad y aislamiento:** `isolcpus`, `nohz_full`, `irqaffinity` y governor `performance` para eliminar variabilidad de planificación. Añadir **CAT** para aislar el LLC.
- **Resiliencia de flujo de control:** `CET` (IBT + Shadow Stack) con `-fcf-protection=full` para endurecimiento frente a ROP/JOP.
- **Sincronización determinista:** `SERIALIZE` para puntos de sincronización sin el coste de `LFENCE`.

---

# PARTE II — ARM64 / AArch64 SOBRE LINUX

## II.1 Base arquitectónica

**Advanced SIMD (NEON) y punto flotante son obligatorios en AArch64.** El resto de capacidades relevantes (CRC, cripto, DotProd, FP16, SVE) son **features arquitectónicas cuya presencia debe comprobarse**. Esta es la diferencia fundamental respecto a x86: el nivel `armv8-a` no implica cripto ni CRC.

| Nivel | Aportación |
|---|---|
| ARMv8.0 | ASIMD, FP, AArch64 |
| **ARMv8.1** | **CRC32/CRC32C obligatorio**, **LSE (atómicos)**, mejoras de exclusivas |
| ARMv8.2 | FP16 aritmético, DotProd, RAS, SVE opcional |
| ARMv8.3 | Pointer authentication, `FJCVTZS`, aritmética compleja |
| ARMv8.4 | DotProd obligatorio, TLBI mejorado, **MPAM** |
| ARMv8.5 | **RNG (`RNDR`)**, **MTE**, BTI |
| ARMv8.6 | I8MM y BF16 obligatorios, ECV |
| ARMv8.7 | **WFxT** (WFIT/WFET) |
| ARMv8.8 / v9.3 | **MOPS** (copia/llenado de memoria por instrucción) |
| ARMv8.9 / v9.4 | **CSSC** (popcount/ctz escalares), LUT |
| ARMv9.x | **SVE2 obligatorio** en el perfil A |

## II.2 Catálogo de features y su propósito

| Feature | Propósito | Acceso C | Flag |
|---|---|---|---|
| **FEAT_CRC32** | CRC‑32 IEEE y CRC‑32C por instrucción | `__crc32b/h/w/d`, `__crc32cb/ch/cw/cd` (`<arm_acle.h>`) | `+crc` |
| **FEAT_AES** | Rondas AES | `vaeseq_u8`, `vaesdq_u8`, `vaesmcq_u8`, `vaesimcq_u8` | `+crypto` / `+aes` |
| **FEAT_PMULL** | Multiplicación polinómica 64→128: **CRC folding y GHASH** | `vmull_p64`, `vmull_high_p64` | `+crypto` |
| **FEAT_SHA1 / SHA256** | Hash por instrucción | `vsha1cq_u32`, `vsha256hq_u32`, `vsha256su0q_u32` | `+sha2` |
| **FEAT_SHA512 / SHA3 / SM3 / SM4** | Hash y cripto adicionales | `vsha512hq_u64`, `veor3q_u8`, `vrax1q_u64`, `vsm3ss1q_u32`, `vsm4eq_u32` | `+sha512 +sha3 +sm3 +sm4` |
| **FEAT_FP16** | Aritmética FP16 vectorial | `float16x8_t`, `vaddq_f16` | `+fp16` |
| **FEAT_DotProd** | `SDOT`/`UDOT` INT8→INT32 | `vdotq_s32`, `vdotq_u32` | `+dotprod` |
| **FEAT_I8MM** | `SMMLA`/`UMMLA`/`USMMLA`: producto matricial INT8 | `vmmlaq_s32` | `+i8mm` |
| **FEAT_BF16** | BF16 y dot‑product mixto | `vbfdotq_f32`, `vcvtq_f32_bf16` | `+bf16` |
| **FEAT_LSE** | Atómicos de una instrucción (`LDADD`, `CAS`, `SWP`, `STADD`) | `__atomic_*` con `+lse` | `+lse` |
| **FEAT_LRCPC / LRCPC2** | Adquirencia de carga (`LDAPR`) | `__atomic_load_n(…ACQUIRE)` | `+rcpc` |
| **FEAT_DPB / DPB2** | Limpieza a punto de persistencia (`DC CVAP`) | `__builtin_arm_dc_cvap` | `+dpb` |
| **FEAT_FlagM / FlagM2** | Manipulación de flags sin ramas | Generado por compilador | `+flagm` |
| **FEAT_FRINTTS** | Redondeo FP→entero con saturación a rango | `vrnd32zq_f32` | `+frintts` |
| **FEAT_FCMA / JSCVT** | Aritmética compleja; conversión JS | `vcmlaq_f32`, `__jcvt` | `+fcma +jscvt` |
| **FEAT_RNG** | Entropía arquitectónica | `__rndr`, `__rndrrs` | `+rng` |
| **FEAT_MTE** | Etiquetado de memoria: detección de errores en hardware | Intrínsecos y etiquetas de compilador | `+memtag` |
| **FEAT_PAuth / BTI** | Firma de punteros y destino de salto válido | `-mbranch-protection=standard` | — |
| **FEAT_MOPS** | **Copia/llenado de memoria microcodificados y reiniciables** | `memcpy`/`memset` de libc; intrínsecos ACLE | `+mops` |
| **FEAT_CSSC** | **`CNT` (popcount), `CTZ`, `ABS`, `SMAX/SMIN` escalares** | ACLE / generación automática | `+cssc` |
| **FEAT_WFxT** | `WFIT`/`WFET`: espera con timeout | ACLE | `+wfxt` |
| **FEAT_ECV** | Contador mejorado y virtualización de temporización | `CNTVCT_EL0` | `+ecv` |
| **FEAT_MPAM** | Particionado de memoria y caché | Configuración de firmware/SO | `+mpam` |
| **FEAT_SVE / SVE2** | Vectorial de longitud agnóstica con predicación | `<arm_sve.h>` | `+sve` / `+sve2` |
| **FEAT_SME / SME2** | Tiles ZA y modo streaming | `<arm_sme.h>` | `+sme` |

## II.3 CRC en AArch64

ARM proporciona **ambos polinomios en hardware**, lo que la distingue de x86:

```c
#include <arm_acle.h>
/* CRC-32 IEEE 802.3 (zlib/Ethernet): init y XOR final por software */
uint32_t crc32_ieee(uint32_t crc, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    while (n >= 8) { uint64_t w; __builtin_memcpy(&w,p,8); crc = __crc32d(crc, w); p+=8; n-=8; }
    while (n--) crc = __crc32b(crc, *p++);
    return crc;
}
/* CRC-32C Castagnoli */
uint32_t crc32c_arm(uint32_t crc, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    while (n >= 8) { uint64_t w; __builtin_memcpy(&w,p,8); crc = __crc32cd(crc, w); p+=8; n-=8; }
    while (n--) crc = __crc32cb(crc, *p++);
    return crc;
}
```

**Escalado adicional:** con `FEAT_PMULL` se aplica folding polinómico sobre bloques grandes; con **SVE2 `PMULLB/PMULLT`** el folding es vectorial y de longitud agnóstica.

## II.4 Cripto y hash

| Operación | Secuencia NEON |
|---|---|
| AES‑128 encrypt | `vaeseq_u8` + `vaesmcq_u8` por ronda; `vaeseq_u8` final + XOR de clave |
| AES decrypt | `vaesdq_u8` + `vaesimcq_u8` |
| GHASH/GCM | `vmull_p64` + reducción; `vmull_high_p64` para el término alto |
| SHA‑256 | `vsha256hq_u32` / `vsha256h2q_u32` + `vsha256su0q_u32` / `vsha256su1q_u32` |
| SHA‑1 | `vsha1cq_u32`, `vsha1pq_u32`, `vsha1mq_u32`, `vsha1su0q_u32`, `vsha1su1q_u32` |
| SHA‑512 | `vsha512hq_u64`, `vsha512h2q_u64`, `vsha512su0q_u64`, `vsha512su1q_u64` |
| SHA‑3 | `veor3q_u8`, `vrax1q_u64`, `vxarq_u64`, `vbcaxq_u8` |
| SM3 / SM4 | `vsm3ss1q_u32`, `vsm3tt1aq_u32` / `vsm4eq_u32`, `vsm4ekeyq_u32` |

**Nota de compilación:** `-march=armv8-a` **no habilita** cripto ni CRC. Se requiere `+crc` y `+crypto` (o los sub‑features) incluso cuando el hardware los implementa.

**Nota de resiliencia:** las instrucciones criptográficas ARM tienen **latencia fija por diseño**, lo que las hace intrínsecamente resistentes a ataques de temporización.

## II.5 SIMD NEON de propósito general

| Familia | Intrínsecos | Aplicación |
|---|---|---|
| Aritmética saturada | `vqaddq_u8`, `vqsubq_s16`, `vqmovn_s32` | DSP sin desbordamiento |
| Comparación y máscaras | `vceqq_u8`, `vcgtq_s8`, `vbslq_u8` | Selección sin ramas |
| Tablas y permutes | `vqtbl1q_u8`, `vqtbl4q_u8`, `vzip1q_u8`, `vuzp2q_u8` | Codificación, interleaving, layout |
| Reducciones | `vmaxvq_u8`, `vaddvq_u32`, `vminvq_s16` | Búsquedas, checksums, estadística |
| Ancho creciente | `vmull_u8`, `vpadalq_u16` | Sumas sin pérdida de precisión |
| Dot product INT8 | `vdotq_s32` | Inferencia y correlación |
| Matrices INT8 | `vmmlaq_s32` | GEMM cuantizado |
| Polinómico | `vmull_p64` | CRC, GCM, coding |

## II.6 SVE y SVE2: aceleración más allá del SIMD clásico

**Modelo:** longitud de vector implementada (VL) entre 128 y 2048 bits en múltiplos de 128, **desconocida en compilación**. El código se escribe agnóstico de VL con predicados.

```c
#include <arm_sve.h>
/* Suma saturada de bytes, sin epílogo escalar y con WCET acotado por iteraciones */
void sat_add_u8(uint8_t *dst, const uint8_t *a, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i += svcntb()) {
        svbool_t pg = svwhilelt_b8(i, n);
        svuint8_t va = svld1_u8(pg, a + i), vb = svld1_u8(pg, b + i);
        svst1_u8(pg, dst + i, svqadd_u8_x(pg, va, vb));
    }
}
```

**Determinismo de SVE:** el número de iteraciones del bucle es **exactamente `ceil(n / VL)`**, donde `VL` se conoce en runtime. No hay epílogo escalar, no hay ramas de datos. El **WCET se calcula como `ceil(n / VL_min) × coste_por_iteración`**, donde `VL_min` es el mínimo ancho garantizado por la arquitectura (128 bits en SVE).

**SVE2 incorpora bloques que no existen en NEON:**

| Bloque | Instrucciones | Aplicación |
|---|---|---|
| Manipulación de bits | `BDEP`, `BEXT`, `BGRP` | Empaquetado/desempaquetado de campos, tramas, índices |
| Polinómico | `PMULLB`, `PMULLT` | CRC y GHASH vectoriales |
| Búsqueda de patrones | `MATCH`, `NMATCH` | `strchr`/`memchr` vectorizados, parseo |
| Histogramas | `HISTCNT`, `HISTSEG` | Estadística, compresión, indexación |
| Cripto | `AESE/AESD/AESMC/AESIMC`, `SM4E`, `SM4EKEY`, `EOR3`, `RAX1`, `XAR`, `BCAX` | Cifrado y hash vectoriales |
| Producto punto | `CDOT`, `USDOT`, `SUDOT` | DSP e inferencia |
| Gestión de flujo | `COMPACT`, `TBL`, gathers/scatters | Compactación de columnas, datos dispersos |

## II.7 SME y SME2

**SME** añade el almacenamiento de tiles **ZA**, el modo *streaming* y productos exteriores; **SME2** amplía el conjunto con operaciones multi‑vector. Está definido para ARMv9 y requiere soporte explícito del sistema operativo (en Linux, gestión de VL vía `prctl` y habilitación de estado streaming) y del compilador (`<arm_sme.h>`, atributos de modo streaming). Su disponibilidad efectiva se comprueba con `HWCAP2_SME` / `HWCAP2_SME2`.

**Relevancia para tiempo real:** SME ofrece **latencia casi cero** para operaciones matriciales en el clúster de CPU, siendo preferible a GPU cuando la latencia determinista importa más que el throughput. En Apple M4, el cálculo de un banco de 65 536 resonadores se redujo de **1.59 ms (NEON) a 0.44 ms (SME)** por mediana, manteniendo una latencia muy inferior a la GPU.

## II.8 Atómicos, memoria, temporización y particionado

- **LSE** sustituye los bucles `LDXR/STXR` por instrucciones atómicas únicas: menor jitter y mejor comportamiento bajo contención. Es obligatorio desde ARMv8.1.
- **MOPS** ejecuta copia/llenado como secuencia microcodificada **reiniciable ante interrupción**, eliminando el bucle y sus ramas del camino crítico. El tiempo es proporcional al tamaño y **no depende del contenido**.
- **CSSC** aporta por fin **popcount y `CTZ` escalares** en el ISA A64, útiles en bitmaps y asignadores sin recurrir a NEON ni al pipeline vectorial.
- **DPB/DPB2** permite limpiar líneas hasta el punto de persistencia, necesario en buffers compartidos con DMA persistente.
- **WFxT** habilita esperas de bajo consumo con fecha límite, sin temporizador externo.
- **MPAM** (ARMv8.4+) permite particionar **ancho de banda de memoria y caché** de forma estandarizada. Combinado con **cache coloring** (en sistemas virtualizados o con parches de Linux), es el mecanismo para **eliminar la interferencia de caché** entre tareas de tiempo real.

## II.9 Mapa de silicio ARM64 (SBC, mini‑PC, servidor)

| Plataforma | Núcleos | Capacidades relevantes confirmables por HWCAP |
|---|---|---|
| Raspberry Pi 3 / Zero 2 W (BCM2837/2710) | Cortex‑A53 | ASIMD, **CRC32**; **sin extensiones criptográficas** |
| Raspberry Pi 4 (BCM2711) | Cortex‑A72 | ASIMD, **CRC32**; **sin extensiones criptográficas** |
| **Raspberry Pi 5 (BCM2712)** | Cortex‑A76 | ASIMD, CRC32, **AES/PMULL/SHA1/SHA2**, **DotProd**, FP16, **LSE**, LRCPC, DCPop |
| Rockchip RK3399 | A72 + A53 | ASIMD, CRC32 |
| Rockchip RK3566/RK3568 | Cortex‑A55 | ARMv8.2: CRC32, cripto, DotProd, FP16, LSE |
| **Rockchip RK3588** | A76 + A55 | Igual que A76 + A55; NPU y VPU propios |
| Amlogic S905X3/X4, A311D | A55 / A73+A53 | ARMv8.x con cripto y DotProd en los A55 |
| Allwinner H616/H618 | Cortex‑A53 | ASIMD, CRC32 |
| NXP i.MX8M Mini/Plus | A53 (+ M4/M7 en el mismo SoC) | ASIMD, CRC32 |
| NXP i.MX93 | A55 + **Cortex‑M33** + **Ethos‑U65** | ARMv8.2 en A55; NPU y MCU en el mismo encapsulado |
| NVIDIA Jetson Nano / Xavier / Orin | A57 / Carmel / **A78AE** | ARMv8.0 / v8.2 con cripto y DotProd en las generaciones v8.2 |
| Ampere Altra / AWS Graviton2 | Neoverse N1 | ARMv8.2 + LSE, cripto, DotProd; **sin SVE** |
| AWS Graviton3 | Neoverse V1 | **SVE (256 b)**, BF16, cripto |
| AWS Graviton4 / Google Axion | Neoverse V2 | **SVE2**, cripto, DotProd, I8MM, BF16 |
| **CIX P1 (Radxa Orion O6, Orange Pi 6 Plus)** | A720 + A520 (ARMv9) | **SVE2** en el perfil v9; confirmar `HWCAP2_SVE2` |
| Snapdragon X (mini‑PC Windows/Linux) | Oryon | Capacidades ARMv8.x avanzadas; comprobar HWCAP en el equipo |
| Apple Silicon bajo Linux (Asahi) | Ver Parte III | Mismo conjunto que macOS, con soporte de kernel según generación |

## II.10 Detección y compilación

```c
#include <sys/auxv.h>
#include <asm/hwcap.h>
#include <stdio.h>
static void probe_arm64(void)
{
    unsigned long h = getauxval(AT_HWCAP), h2 = getauxval(AT_HWCAP2);
    printf("crc32=%d aes=%d pmull=%d sha2=%d dotprod=%d sve=%d\n",
        !!(h & HWCAP_CRC32), !!(h & HWCAP_AES), !!(h & HWCAP_PMULL),
        !!(h & HWCAP_SHA2), !!(h & HWCAP_ASIMDDP), !!(h & HWCAP_SVE));
    printf("sve2=%d rng=%d mte=%d\n",
        !!(h2 & HWCAP2_SVE2), !!(h2 & HWCAP2_RNG), !!(h2 & HWCAP2_MTE));
}
```

| Objetivo | Flags |
|---|---|
| SBC ARMv8.0 con CRC | `-march=armv8-a+crc` |
| SBC ARMv8.2 (A55/A76) | `-march=armv8.2-a+crc+crypto+dotprod+fp16` |
| ARMv8.6 (I8MM/BF16) | `-march=armv8.6-a+crc+crypto+i8mm+bf16` |
| SVE / SVE2 | `-march=armv8.2-a+sve` / `-march=armv9-a+sve2` |
| CPU concreta | `-mcpu=cortex-a76`, `-mcpu=neoverse-n1`, `-mcpu=neoverse-v2` |
| Endurecimiento | `-mbranch-protection=standard` |

**SVE:** el VL puede fijarse en runtime con `prctl(PR_SVE_SET_VL, …)`. Para WCET, el presupuesto se calcula por **número de iteraciones**, no por VL.

## II.11 Resiliencia en ARM64

- **PAuth + BTI** (`-mbranch-protection=standard`): firma de punteros y destino de salto válido. **Obligatorio** para resiliencia frente a ROP/JOP.
- **MTE**: etiquetado de memoria con detección en hardware de accesos inválidos. Reduce drásticamente la explotabilidad de bugs de memoria (use‑after‑free, buffer overflow).
- **TrustZone** (en SoC que lo implementan): aislamiento de código seguro y no seguro.
- **DCLS / TCLS** (en MCU de seguridad, ver V.10): redundancia espacial a nivel de núcleo.

---

# PARTE III — APPLE SILICON (macOS)

## III.1 Capacidades de CPU

Apple Silicon implementa AArch64 con un conjunto de features que se consulta de forma fiable mediante `sysctl`. Todas las generaciones disponen de:

- **Advanced SIMD (NEON)** y punto flotante.
- **CRC32 y CRC32C** (`FEAT_CRC32`).
- **AES, PMULL, SHA1, SHA256** (`FEAT_AES`, `FEAT_PMULL`, `FEAT_SHA1`, `FEAT_SHA256`).
- **SHA512** (`FEAT_SHA512`).
- **DotProd** y **FP16**.
- **LSE** (atómicos), **Pointer Authentication**, **LRCPC**, **DPB**, **JSCVT**, **FlagM**.

Las features de aparición posterior (**BF16, I8MM, SME**) se consultan por generación con las claves `hw.optional.arm.FEAT_*`. **SVE/SVE2 no forma parte del conjunto Apple**; la ruta vectorial es NEON, y la ruta matricial arquitectónica es **SME** en las generaciones que la implementan (M4 y posteriores). **SME** ofrece latencia casi cero para operaciones matriciales en el clúster de CPU, siendo preferible a GPU cuando la latencia determinista importa.

## III.2 Bloques de aceleración fuera de la CPU

| Bloque | Función | Acceso desde C puro |
|---|---|---|
| **AMX** | Coprocesor matricial utilizado por Accelerate/BLAS | **Sin ABI pública**; se accede mediante frameworks. No forma parte de una capa portable |
| **SME (ZA / streaming)** | Producto exterior y tiles, en las generaciones que lo implementan (M4+) | `<arm_sme.h>` con toolchain y macOS que lo habiliten; comprobar `FEAT_SME` |
| **Apple Neural Engine (ANE)** | Inferencia de redes neuronales | Core ML / ANECompiler |
| **GPU** | Cómputo masivo y gráficos | Metal |
| **Motores de medios** | Codificación/decodificación de vídeo, incluidos ProRes y HEVC; decodificación AV1 en generaciones recientes | VideoToolbox / AVFoundation |
| **Secure Enclave** | AES/SHA/PKA/TRNG, custodia de claves, biometría | Security framework |
| **Motor de cifrado de almacenamiento** | Cifrado inline del almacenamiento | Integrado en el sistema de ficheros |

**Consecuencia de diseño:** desde C puro sin dependencias, la superficie explotable en Apple Silicon es **NEON + CRC + cripto + hash + atómicos + SME**. El resto se encapsula como backend opcional.

## III.3 Detección

```bash
for f in neon AdvSIMD fp16 \
         arm.FEAT_CRC32 arm.FEAT_AES arm.FEAT_PMULL arm.FEAT_SHA1 \
         arm.FEAT_SHA256 arm.FEAT_SHA512 arm.FEAT_DotProd \
         arm.FEAT_BF16 arm.FEAT_I8MM arm.FEAT_SME arm.FEAT_LSE; do
  printf "%-24s = %s\n" "$f" "$(sysctl -n hw.optional.$f 2>/dev/null || echo no-expuesto)"
done
```

Desde C: `sysctlbyname("hw.optional.arm.FEAT_CRC32", &val, &len, NULL, 0)`.

## III.4 Compilación

| Objetivo | Flags |
|---|---|
| Portable Apple Silicon | `-mcpu=apple-m1` (o `-arch arm64` con features explícitas) |
| CRC + cripto explícitos | `-march=armv8.4-a+crc+crypto+dotprod+fp16` |
| SME (M4+) | `-march=armv9-a+sme` (verificar soporte del toolchain) |
| Universal binary | `-arch arm64 -arch x86_64` con dispatch por `__aarch64__` / `__x86_64__` |
| Apple Intel | `-march=x86-64-v3` (mismos intrínsecos que la Parte I) |
| Endurecimiento | `-mbranch-protection=standard` |

## III.5 Determinismo y resiliencia en Apple Silicon

- **SME** ofrece la ruta de menor latencia para operaciones matriciales; su uso evita el jitter de despacho a GPU.
- **Secure Enclave** para custodia de claves y operaciones criptográficas sensibles.
- **Pointer Authentication** activo por defecto en el sistema.
- **AMX** no tiene ABI pública estable; **no es apto para código portable ni para WCET acotado** (el framework Accelerate puede cambiar de ruta entre versiones).

---

# PARTE IV — RISC‑V 64 SOBRE LINUX

## IV.1 Perfiles y modelo de extensiones

RISC‑V compone la capacidad de la máquina por **extensiones**, no por niveles de microarquitectura. Los perfiles **RVA20/RVA22/RVA23** fijan conjuntos obligatorios para software de aplicación; **RVA23 hace obligatorio el vector (V)** y un conjunto de extensiones de manipulación de bits y cripto vectorial. La cadena de extensiones real se lee en `/proc/cpuinfo` (campo `isa`) y se consulta de forma robusta con `riscv_hwprobe`.

## IV.2 Manipulación de bits y CRC

| Extensión | Instrucciones | Propósito |
|---|---|---|
| **Zbb** | `clz`, `ctz`, `cpop`, `rol`, `ror`, `rev8`, `orc.b`, `min/max`, `sext.b/h`, `andn/orn/xnor` | Bitmanip general, popcount, endianness, búsqueda de cadenas |
| **Zba** | `sh1add`, `sh2add`, `sh3add`, `add.uw`, `slli.uw` | Cálculo de direcciones de arrays y estructuras |
| **Zbs** | `bset`, `bclr`, `binv`, `bext` | Manipulación de bits individuales |
| **Zbc** | **`clmul`, `clmulh`, `clmulr`** | **CRC por folding**, GHASH, códigos correctores |
| **Zbkb** | `brev8`, `pack`, `unpack`, `zip`, `unzip`, `rol/ror` | Reflexión de bits para CRC, permutaciones criptográficas |
| **Zbkx** | `xperm4`, `xperm8` | Permutaciones arbitrarias de nibbles/bytes |
| **Zicond** | `czero.eqz`, `czero.nez` | Selección sin rama → tiempo de ejecución más uniforme |
| **Zicbom / Zicbop / Zicboz** | `cbo.clean/flush/inval`, `prefetch.*`, `cbo.zero` | **Coherencia con DMA**, prefetch, zeroing de bloques |
| **Zacas / Zawrs** | `amocas.*`, `wrs.nto/sto` | Lock‑free y espera de bajo consumo |
| **Zfa / Zfh / Zfbfmin** | Constantes FP, redondeos; FP16; BF16 | DSP e inferencia |

**CRC en RISC‑V:** el ISA no define instrucción CRC dedicada. La ruta acelerada es **multiplicación sin acarreo**: `Zbc` en escalar y **`Zvbc` (`vclmul`/`vclmulh`) en vectorial**, con `Zbkb.brev8` para la reflexión de bits cuando el protocolo lo exige.

**`Zicond` para determinismo:** `czero.eqz` / `czero.nez` eliminan ramas en bucles con condiciones, **uniformizando el tiempo de ejecución** y facilitando el análisis de WCET.

## IV.3 Cripto: escalar y vectorial

| Extensión | Contenido | Propósito |
|---|---|---|
| **Zknd / Zkne** | `aes64es`, `aes64esm`, `aes64ds`, `aes64dsm`, `aes64ks1i`, `aes64ks2` (RV64) | Rondas y clave AES |
| **Zknh** | `sha256sig0/1`, `sha256sum0/1`, `sha512sig0/1`, `sha512sum0/1` | SHA‑2 |
| **Zksed / Zksh** | `sm4ed`, `sm4ks`, `sm3p0`, `sm3p1` | SM4 / SM3 |
| **Zkn / Zks / Zkt** | Agrupaciones + **ejecución con tiempo independiente de los datos** | Cripto resistente a temporización |
| **Zkr** | Fuente de entropía arquitectónica | Sembrado de DRBG |
| **Zvbb** | `vbrev`, `vbrev8`, `vclz`, `vctz`, `vcpop`, `vwsll`, `vrev8`, `vandn` | Bitmanip vectorial |
| **Zvbc** | `vclmul`, `vclmulh` | **CRC/GHASH vectorial** |
| **Zvkg** | `vghsh`, `vgmul` | GHASH/GCM |
| **Zvkned** | `vaesef`, `vaesem`, `vaesdf`, `vaesdm`, `vaeskf1/2`, `vaesz` | AES vectorial |
| **Zvknh[a,b]** | `vsha2ms`, `vsha2ch`, `vsha2cl` | SHA‑2 vectorial |
| **Zvksed / Zvksh** | `vsm4k`, `vsm4r`, `vsm3me`, `vsm3c` | SM4 / SM3 vectoriales |
| **Zvkt** | Tiempo independiente de datos en vector | Cripto segura |
| **Zvfh / Zvfbfmin / Zvfbfwma** | FP16, BF16, MAC con ensanchamiento | ML |

**`Zkt` / `Zvkt` como pilar de resiliencia:** certifican que un subconjunto de instrucciones criptográficas tiene **tiempo de ejecución independiente de los datos procesados**. Sin `Zkt`, un binario puede ser vulnerable a extracción de claves por análisis de tiempo (como CVE‑2019‑1547 en OpenSSL). Es la contrapartida RISC‑V de la latencia fija de AES‑NI/SHA‑NI en x86 y de las instrucciones criptográficas ARM.

## IV.4 RVV 1.0: modelo de programación

RVV es **agnóstico de VLEN y de LMUL**. El bucle se escribe con `vsetvl`, que devuelve el número de elementos procesables en la iteración:

```c
#include <riscv_vector.h>
void sat_add_u8_rvv(uint8_t *d, const uint8_t *a, const uint8_t *b, size_t n)
{
    while (n) {
        size_t vl = __riscv_vsetvl_e8m4(n);
        vuint8m4_t va = __riscv_vle8_v_u8m4(a, vl);
        vuint8m4_t vb = __riscv_vle8_v_u8m4(b, vl);
        __riscv_vse8_v_u8m4(d, __riscv_vsaddu_vv_u8m4(va, vb, vl), vl);
        a += vl; b += vl; d += vl; n -= vl;
    }
}
```

Capacidades clave: `vrgather` (permutación arbitraria), `vcompress` (compactación por máscara), `vslideup/down` (desplazamientos de flujo), `vredsum/vredmax` (reducciones), gathers/scatters indexados, aritmética con máscara y ensanchamiento/estrechamiento controlado por SEW.

**Regla de determinismo:** el presupuesto de WCET se define por número de iteraciones `vsetvl`, nunca por un VLEN supuesto. Como en SVE, el número de iteraciones es `ceil(n / VL)` con `VL` conocido en runtime.

## IV.5 RVV 0.7.1 (implementaciones T‑Head)

Varias plataformas Linux usan la versión previa del vector (0.7.1), **binariamente incompatible con RVV 1.0**. Requieren toolchain específico y una ruta de código separada en la HAL. La detección no puede basarse en `__riscv_vector` estándar: se identifica por el modelo de CPU (`mvendorid`/`marchid`/`mimpid`) y por la cadena `isa` del kernel.

## IV.6 Mapa de silicio RISC‑V con Linux

| Plataforma | Núcleo | Vectorial | Notas de aceleración |
|---|---|---|---|
| **StarFive VisionFive 2 (JH7110)** | SiFive U74 ×4 | — | RV64GC; VPU/ISP/GPU propios del SoC |
| **SiFive HiFive Unmatched (FU740)** | U74 ×4 + S7 | — | RV64GC, PCIe |
| **SpacemiT K1 / X60** (Banana Pi BPI‑F3, Milk‑V Jupiter, MusePi) | X60 ×8 | **RVV 1.0, VLEN 256** | Perfil RVA22; primera hornada de SBC con RVV estándar |
| **Allwinner D1 / D1s** (Lichee RV, MangoPi MQ‑Pro) | T‑Head C906 | **RVV 0.7.1** | Motor de vídeo y 2D propios del SoC |
| **T‑Head TH1520** (LicheePi 4A, BeagleV‑Ahead) | C910 ×4 | **RVV 0.7.1** | NPU y VPU del SoC |
| **Sophgo SG2042** (Milk‑V Pioneer) | C920 ×64 | **RVV 0.7.1** | Estación de trabajo RISC‑V |
| **Kendryte K230** | C908 | **RVV 1.0** | KPU y ISP integrados |
| **ESWIN EIC7700X** (HiFive Premier P550, Milk‑V Megrez) | SiFive P550 ×4 | — | RV64GC; NPU del SoC |
| **Microchip PolarFire SoC** (Icicle) | U54 ×4 + E51 | — | Fabric FPGA como acelerador reconfigurable |
| **Renesas RZ/Five** | Andes AX45MP | — | RV64GC |

## IV.7 Detección en Linux

```c
/* riscv_hwprobe: vía soportada para consultar extensiones (Linux 6.4+). */
#include <asm/hwprobe.h>
#include <sys/syscall.h>
#include <unistd.h>
struct riscv_hwprobe pairs[] = {
    { RISCV_HWPROBE_KEY_IMA_EXT_0, 0 },
    { RISCV_HWPROBE_KEY_CPUPERF_0, 0 },
};
syscall(__NR_riscv_hwprobe, pairs, 2, 0, NULL, 0);
/* pairs[0].value: bitmask con V, ZBA, ZBB, ZBS y, según versión de kernel,
   ZVBB, ZVBC, ZVKG, ZVKN, ZVKS, ZKT, etc. */
```

`AT_HWCAP` en RISC‑V sólo refleja las letras base (I, M, A, F, D, C, V); **no es suficiente** para Zbb/Zbc ni para cripto vectorial. La referencia autoritativa es `Documentation/arch/riscv/hwprobe.rst` del kernel.

## IV.8 Compilación

| Objetivo | Flags |
|---|---|
| RV64 base | `-march=rv64gc -mabi=lp64d` |
| Con vector | `-march=rv64gcv -mabi=lp64d` |
| Bitmanip + CRC | `-march=rv64gc_zba_zbb_zbc_zbs_zbkb` |
| Vector + bitmanip vectorial + CRC | `-march=rv64gcv_zvbb_zvbc_zba_zbb_zbc_zbs` |
| Cripto escalar | `-march=rv64gc_zknd_zkne_zknh_zkt` |
| Cripto vectorial | `-march=rv64gcv_zvkned_zvknhb_zvkg_zvkt` |
| T‑Head (0.7.1) | Toolchain del fabricante con `-march=rv64gcv0p7_xtheadc` (según distribución) |

## IV.9 Resiliencia y determinismo en RISC‑V

- **`Zkt` / `Zvkt`:** cripto de tiempo constante, resistente a ataques de canal lateral.
- **`Zicond`:** selección sin rama, tiempo uniforme.
- **PMP (Physical Memory Protection):** protección de regiones de memoria para M‑mode/U‑mode.
- **Lockstep (DCLS/TCLS):** implementaciones académicas verificadas (KU Leuven DCLS con ECC y scrubbing; SafeTCLS para RISC‑V) demuestran viabilidad industrial de la redundancia espacial.
- **Herramientas de WCET multicore** (LDRA) para RISC‑V: viabilidad industrial del tiempo real en arquitecturas abiertas.

---

# PARTE V — MCU DEL CONJUNTO OBJETIVO

## V.1 RP2040 — Cortex‑M0+ dual, 133 MHz

### V.1.1 Núcleo
- **Multiplicador de un ciclo** (configuración del M0+ en RP2040).
- Sin DSP SIMD, sin FPU, sin división por instrucción: la aritmética de 32 bits se apoya en el divisor SIO y en técnicas SWAR.

### V.1.2 Divisor hardware (SIO)
- División **con signo y sin signo de 32 bits**, entregando **cociente y resto simultáneamente en 8 ciclos**.
- **No bloquea la CPU**: el resultado se lee cuando se necesita, permitiendo solapar trabajo útil.
- Registros: `DIV_UDIVIDEND`, `DIV_UDIVISOR`, `DIV_SDIVIDEND`, `DIV_SDIVISOR`, `DIV_QUOTIENT`, `DIV_REMAINDER`, `DIV_CSR`.

### V.1.3 Interpoladores (INTERP0 / INTERP1, dos por núcleo)
Unidad aritmética y de generación de direcciones conectada al puerto de E/S de un ciclo:

| Función | Detalle |
|---|---|
| Desplazamiento + máscara | Shift derecha de 0 a 31 sobre `ACCUM0/1`, máscara `MASK_LSB..MASK_MSB`, extensión de signo |
| Suma de base | Tres sumadores (`BASE0`, `BASE1`, `BASE2`) → resultados `PEEK0/1/2` |
| **Auto‑avance (`POP`)** | Al leer `POP0/1/2`, el hardware suma `BASE0→ACCUM0` y `BASE1→ACCUM1` en el mismo ciclo: recorrido de arrays sin instrucciones de incremento |
| **Mezcla lineal (INTERP0)** | `BASE0 + (α/256)·(BASE1−BASE0)`, con α tomado de los 8 bits altos de `ACCUM1`, con o sin signo |
| **Clamp (INTERP1)** | Recorte instantáneo entre `BASE0` (mínimo) y `BASE1` (máximo) |

**Aplicaciones:** LUT interpoladas, mezcla de audio y alfa, coordenadas U/V, punteros de DMA por hardware, saturación de PID y filtros.

### V.1.4 DMA (12 canales) y sniffer
| Capacidad | Detalle |
|---|---|
| Transferencia | Memoria↔memoria, periférico↔memoria, periférico↔periférico; hasta una palabra de 32 b por ciclo de bus |
| **Encadenamiento** | Un canal dispara otro al completar; un canal puede reescribir los registros de control de un segundo canal → **listas de transferencia sin interrupciones** |
| **Ring mode** | Envoltura automática de punteros en potencias de 2 (2 B a 32 KB) |
| **Pacing timers** | 4 generadores de ritmo fraccional `X/Y` para cadencia exacta de periféricos |
| **Sniffer** | Cálculo sobre el flujo del canal: **SUM (32 b)**, **XOR**, **CRC‑32 (0x04C11DB7)**, **CRC‑16‑CCITT (0x1021)** |
| Transformación del resultado | `BSW` (intercambio de bytes), `OUT_REV` (reversión de bits), `OUT_INV` (inversión) **sobre el valor del sniffer**, para obtener la convención reflejada/complementada habitual |

```c
/* CRC-16-CCITT sobre un bloque movido por DMA: cero ciclos de CPU. */
#include "hardware/dma.h"
static inline void sniff_crc16_start(int ch) {
    dma_hw->sniff_data = 0xFFFFu;                       /* semilla */
    dma_hw->sniff_ctrl = (1u << DMA_SNIFF_CTRL_EN_LSB)
                       | ((uint32_t)ch << DMA_SNIFF_CTRL_DMACH_LSB)
                       | (DMA_SNIFF_CTRL_CALC_VALUE_CRC16 << DMA_SNIFF_CTRL_CALC_LSB);
}
static inline uint16_t sniff_crc16_get(void) { return (uint16_t)dma_hw->sniff_data; }
```

### V.1.5 PIO (2 bloques × 4 máquinas de estado)
Coprocesador de E/S determinista, **una instrucción por ciclo de reloj**:
- Conjunto de 9 instrucciones: `JMP`, `WAIT`, `IN`, `OUT`, `PUSH`, `PULL`, `MOV`, `IRQ`, `SET`.
- **Serialización/deserialización automática** de 1 a 32 bits con `autopush`/`autopull` y enlace directo a DMA.
- `MOV` con inversión de bits (`MOV x, ::x`), desplazamientos de ISR/OSR, `side-set` y retardos programables.
- Emulación de interfaces: UART, SPI, I2S, buses paralelos, protocolos de LED, Manchester, entre otros.

**Determinismo del PIO:** cada instrucción consume **exactamente un ciclo**, sin caché ni predicción. El presupuesto temporal de una máquina de estado es **predecible por construcción**.

### V.1.6 Resto de bloques
- **PWM:** 8 slices / 16 canales; el canal B puede configurarse como **entrada de conteo de flancos** (medida de frecuencia y pulsos sin interrupción por flanco).
- **XIP:** caché de 16 KB con ventanas alternativas *no‑allocate* y *no‑cache* que permiten **streaming desde flash sin contaminar la caché de instrucciones**.
- USB 1.1, ADC, SPI/UART/I2C, temporizadores y watchdog.

## V.2 RP2350 — Cortex‑M33 dual o Hazard3 dual, 150 MHz

### V.2.1 Núcleos y selección de ISA
El chip arranca en **modo ARM (Cortex‑M33)** o **modo RISC‑V (Hazard3)**. Las capacidades de aceleración difieren:

| Capacidad | Cortex‑M33 | Hazard3 |
|---|---|---|
| Multiplicación | `MUL`/`MLA` 1 ciclo; `UMULL`/`SMLAL` 64 b | `MUL` 1 ciclo |
| División | `SDIV`/`UDIV` en hardware | Divisor iterativo |
| **DSP SIMD32** | **Sí**: `__sadd8`, `__uqadd8`, `__smlad`, `__smlsd`, `__usad8`, `__qadd` | No |
| **FPU** | **FPv5‑SP**: add/sub/mul/FMA; `VDIV`/`VSQRT` ≈14 ciclos | No |
| **DCP (FP64)** | **Sí** | No |
| Bitmanip | `CLZ`, `RBIT`, `REV*`, `UBFX/SBFX/BFI/BFC` | **Zbb** (`cpop`, `clz`, `ctz`, `rol/ror`, `rev8`, `orc.b`), **Zba**, **Zbs**, **Zbkb** (`brev8`, `zip/unzip`, `pack`) |
| Seguridad | TrustZone‑M | PMP |

**DCP:** coprocesador de doble precisión accesible por instrucciones de coprocesador, con suma, resta, multiplicación, división, raíz cuadrada, comparación y conversiones IEEE‑754 bin64.

### V.2.2 Bloques autónomos y de seguridad
| Bloque | Función |
|---|---|
| **SHA‑256** | Motor de compresión por bloque de 512 bits, alimentable por DMA → hash de imágenes o paquetes sin intervención de CPU |
| **TRNG** | Entropía física con acondicionamiento y pruebas de salud continuas |
| **Detectores de glitch** | Detección de inyección de fallos por tensión/reloj |
| **OTP con ECC** | Almacenamiento de claves y configuración con corrección de errores |
| **Secure boot** | Verificación de imagen con SHA‑256 |
| **QMI** | Interfaz QSPI con **dos chip‑selects** y **PSRAM mapeada en memoria** (acceso por punteros, con caché) |
| **HSTX** | Transmisor serie DDR de hasta 8 pines (GPIO12–19), con **expansor de comandos** y **codificador TMDS de 10 bits** para DVI. Tasa por lane = 2× reloj de sistema; 640×480@60 requiere 252 Mbit/s por lane. **Salida DVI 720p30 con cero uso de CPU** (solo DMA). |

### V.2.3 DMA, PIO, PWM
- **DMA: 16 canales**, con el mismo sniffer (SUM/XOR/CRC‑32/CRC‑16‑CCITT), encadenamiento, ring mode y pacing timers.
- **PIO: 3 bloques × 4 SM = 12 máquinas de estado**, con modos de FIFO que permiten acceso indexado al RX FIFO y acceso rápido a registros desde los núcleos mediante instrucciones de coprocesador.
- **PWM: 12 slices / 24 canales**, con conteo de flancos en el canal B.
- **Interpoladores:** dos por núcleo, con la misma funcionalidad que en RP2040.
- **XIP:** caché de 16 KB con ventanas de streaming.

## V.3 STM32 — por línea y por bloque

### V.3.1 Capacidad de núcleo

| Línea | Núcleo | DSP SIMD32 | FPU | Caché / aceleración de flash |
|---|---|---|---|---|
| F0, G0 | M0 / M0+ | — | — | Prefetch de flash |
| F1, F2 | M3 | — | — | Prefetch de flash |
| F3, F4, L4 | M4 | **Sí** | SP | **ART Accelerator** en F4 |
| G4 | M4 | **Sí** | SP | Prefetch + CCM SRAM |
| F7 | M7 | **Sí** | SP | **Caché I/D + ART** |
| H7 | M7 | **Sí** | **DP (FPv5‑D16)** | **Caché I/D + ITCM/DTCM** |

**DSP disponible con `<arm_acle.h>`:** `__sadd8`, `__uqadd8`, `__smlad`, `__smlsd`, `__usad8`, `__qadd`, `__ssat`, `__usat`. Todas son operaciones de un ciclo sobre 4×8 b o 2×16 b dentro de un registro de 32 b.

**TCM para determinismo:** el **ITCM** y **DTCM** del STM32H7 tienen **latencia de acceso fija** (sin caché). Ubicar código crítico (ISR, lazos de control) y datos de estado en TCM es la forma estándar de eliminar el jitter de caché en tiempo real.

### V.3.2 Bloque CRC
- **Polinomio programable** (`CRC_POL`), valor inicial programable (`CRC_INIT`) y reflexión de entrada/salida (`REV_IN` byte/halfword/word, `REV_OUT`) en **F0, F3, F7, G0, G4, H7, L4**.
- **Polinomio fijo 0x04C11DB7** en **F1, F2, F4**.
- Con polinomio programable se cubren **CRC‑32 IEEE, CRC‑32C (0x1EDC6F41), CRC‑16‑CCITT (0x1021)** y variantes de 8 bits, ajustando tamaño de dato y reflexión.

### V.3.3 Cripto, hash y aleatoriedad
| Bloque | Líneas | Contenido |
|---|---|---|
| **CRYP** | F4 (variantes con cripto), F7, H7 | AES‑128/192/256 y DES/3DES; ECB/CBC/CTR; **GCM/CCM en F7 y H7**; alimentación por DMA |
| **HASH** | F4 (variantes con cripto), F7, H7, L4 | SHA‑1, SHA‑224/256, MD5, **HMAC**, con DMA |
| **RNG** | F4, F7, H7, L4, G4 | Generador aleatorio con fuente analógica y comprobación de fallo de reloj |

### V.3.4 Matemática dedicada
| Bloque | Líneas | Funciones |
|---|---|---|
| **CORDIC** | **G4** y líneas H7 que lo integran | cos, sin, phase (atan2), modulus (√(x²+y²)), atan, cosh, sinh, atanh, ln, sqrt; formato **q1.31** con precisión e iteraciones configurables; acceso por DMA. **Modo zero‑overhead**: sin polling, sin bloqueo de bus. |
| **FMAC** | **G4** y líneas H7 que lo integran | **FIR e IIR** con buffers internos X1/X2/Y, acumulador extendido y DMA. Opera **en paralelo** al bucle de control. |

**Determinismo de CORDIC/FMAC:** ambos son **coprocesadores síncronos** con latencia fija por operación. En ISR crítica, deben asignarse con presupuesto temporal explícito; en el lazo principal, liberan la CPU para el control.

### V.3.5 Movimiento de datos y gráficos
| Bloque | Líneas | Función |
|---|---|---|
| **DMA / DMA2** | Todas | Transferencias con FIFO, doble buffer, disparo por periférico |
| **MDMA** | H7 | **Listas enlazadas**, empaquetado/desempaquetado, repetición de bloque |
| **BDMA** | H7 | DMA en dominio de bajo consumo |
| **DMA2D (Chrom‑ART)** | F429/F469, F7, H7, L4+ | Blit 2D, relleno, blending, **conversión de formato de píxel** |
| **LTDC / DSI** | F429/F469, F7, H7 | Scan‑out autónomo desde framebuffer |
| **JPEG** | F76x/F77x, H7 | Codificación/decodificación JPEG hardware |
| **DCMI** | F4, F7, H7 | Captura de cámara paralela con DMA |

### V.3.6 Memoria, red y control
- **FMC / QUADSPI / OCTOSPI** con modo mapeado en memoria (XIP) y prefetch.
- **ETH** en F4/F7/H7: **descarga de checksum IPv4/TCP/UDP/ICMP** y **timestamping PTP IEEE 1588**.
- **Timers avanzados (TIM1/TIM8)**: PWM complementario con inserción de tiempo muerto, entrada de fallo, **modo codificador en cuadratura**.
- **HRTIM** en F334 y G4: PWM de alta resolución para conversión de potencia.
- **ADC con oversampling hardware** en G4, L4 y H7; **OPAMP/PGA y comparadores** integrados en G4 y L4.
- **LPTIM/LPUART, RTC y TAMP** para operación en modos de bajo consumo.
- **MPU** para protección de regiones con **tiempo de acceso fijo** (frente a MMU).

## V.4 Microchip SAM

| Familia | Núcleo | Aceleradores |
|---|---|---|
| **SAM3X8E** | Cortex‑M3 | **DMAC**, controladores PIO, **PWM**, TC con **decodificador de cuadratura**, **EMAC** (Ethernet), HSMCI, **TRNG** |
| **SAMD21** | Cortex‑M0+ | **DMAC**, **EVSYS (sistema de eventos periférico→periférico sin CPU)**, SERCOM (USART/SPI/I2C configurables), TCC con generación de patrones, **DSU con cálculo de CRC‑32 sobre rangos de memoria** |
| **SAMD51 / SAME5x** | Cortex‑M4F | **DSP + FPU SP**, **DMAC**, **EVSYS**, **CCL (lógica configurable)**, **QSPI con XIP**, **SDHC**, **TRNG**; **GMAC con descarga de checksum y timestamping IEEE 1588** en las variantes con Ethernet |
| **SAME70 / S70 / V7x** | Cortex‑M7 | **DSP + FPU SP**, **CRCCU (CRC‑32, 0x04C11DB7)**, **ICM (monitor de integridad de memoria con SHA‑1/SHA‑224/SHA‑256 y DMA propio)**, **TRNG**, **XDMAC**, **GMAC con checksum y PTP**, **QSPI XIP**, MCAN (CAN‑FD), HSMCI, TC, PWM |

**ICM como pilar de resiliencia absoluta:** verifica regiones de memoria de forma continua y autónoma, notificando sólo si el hash difiere del esperado. Es un mecanismo de **resiliencia sin coste de CPU**, ideal para sistemas de altísima integridad.

## V.5 NXP LPC176x — Cortex‑M3

- **GPDMA con listas enlazadas (LLI)**: scatter‑gather autónomo entre memoria y periféricos.
- **QEI**: interfaz de codificador en cuadratura con captura de posición e índice.
- **MCPWM**: PWM para control de motores con salidas complementarias, tiempo muerto y entrada de fallo.
- **Ethernet MAC**, **CAN**, **USB**, **I2S**, SSP/SPI, UART, ADC/DAC, RTC.
- Sin DSP SIMD ni FPU: la aritmética intensiva se resuelve con enteros y técnicas SWAR.

## V.6 HDSC HC32F460 — Cortex‑M4F

- **DSP SIMD32 + FPU de precisión simple**.
- **CRC** hardware.
- **DMA** con disparo por eventos mediante **AOS**, que enlaza periféricos sin intervención de CPU.
- **TimerA / Timer6** (PWM avanzado, complementario, tiempo muerto) y **Timer4** con **modo codificador**.
- ADC de alta velocidad, USART/SPI/I2C, USB FS, CAN.

## V.7 AVR ATmega — 8 bits

- **Multiplicador hardware 8×8** (2 ciclos) en los núcleos AVR enhanced.
- Temporizadores con **input capture**, PWM, ADC, USART/SPI/TWI.
- Sin SIMD, sin FPU, sin bloque CRC: el procesamiento se realiza en escalar de 8/16 bits, con aritmética de punto fijo.

## V.8 PRU‑ICSS (AM335x, BeagleBone)

- **Dos núcleos RISC de 32 bits a 200 MHz**, con ejecución de la mayoría de instrucciones en un ciclo, **sin caché y sin predicción**: latencia completamente determinista.
- **Acceso directo a pines** y a memoria compartida con el host ARM.
- Controlador de interrupciones propio y scratchpad banks.
- Uso natural: generación de protocolos y señales de tiempo crítico mientras Linux ejecuta la lógica de aplicación.

## V.9 Proceso MCU sobre host Linux

Cuando el firmware se ejecuta como proceso en un host Linux, dispone de **todo el catálogo de las Partes I–IV** según la CPU: CRC hardware, cripto, SIMD, atómicos, y además `mlockall`, afinidad de núcleo, política `SCHED_FIFO` y aislamiento de interrupciones para acotar el jitter.

## V.10 Lockstep y ECC en MCU

### V.10.1 Redundancia espacial: lockstep

| Modo | Descripción | Latencia / determinismo | Aplicación típica |
|---|---|---|---|
| **DCLS (Dual‑Core LockStep)** | Dos núcleos ejecutan la misma instrucción; un comparador detecta divergencias. | **Latencia de detección fija** (típicamente 1‑2 ciclos). El sistema puede entrar en modo seguro de forma determinista. | MCU de seguridad funcional (TI Hercules, Infineon AURIX, RISC‑V lockstep). |
| **TCLS (Triple‑Core LockStep)** | Tres núcleos; **votación por mayoría**. Tolera **un fallo silencioso** sin interrumpir la ejecución. | La votación introduce **1‑2 ciclos adicionales**; el modo de recuperación puede acotarse a **3‑10 ciclos** con controladores dedicados. | Sistemas de altísima integridad (aviación, automoción nivel ASIL‑D, espacio). |
| **HMR (Hybrid Modular Redundancy)** | Cluster de núcleos RISC‑V que pueden acoplarse **on‑demand** en DCLS o TCLS. | Permite **modo de alto rendimiento** (núcleos independientes) y **modo de alta resiliencia** (lockstep) con conmutación determinista. | RISC‑V de propósito general con requisitos variables de integridad. |

**Implementaciones verificadas:** **KU Leuven** ha fabricado y validado un procesador RISC‑V con **DCLS** y **ECC en todas las memorias on‑chip**, incluyendo **hardware scrubbing** para entornos de radiación. **SafeTCLS** (IEEE, 2026) presenta una implementación de **TCLS para RISC‑V** con **mecanismo de recuperación rápida**. **TI AM263x** y **F29H85x** ofrecen modos **split/lockstep** configurables por software, con **ECC de 32 bits por palabra** en TCM.

### V.10.2 Redundancia de información: ECC y scrubbing

| Técnica | Efecto | Implementación en el conjunto objetivo |
|---|---|---|
| **SEC‑DED** | Corrige 1 bit, detecta 2. Estándar en MCU de seguridad. | STM32H7 (ECC en TCM y SRAM), SAME70 (ECC en memoria), RP2350 (OTP con ECC). |
| **Scrubbing por hardware** | Recorre la memoria periódicamente y reescribe palabras con errores corregidos. **Cero ciclos de CPU** si se hace por DMA. | **SAMRH707** (ICM + ECC), **AM263x** (EDMA + RTI para scrubbing de SRAM). |
| **Scrubbing por software** | Rutina que lee y reescribe bloques. Coste de CPU proporcional al tamaño. | Implementable en cualquier MCU; debe ejecutarse en **ventanas de idle** para no afectar al WCET. |
| **ICM (Integrity Check Monitor)** | Motor autónomo que calcula SHA‑1/SHA‑224/SHA‑256 sobre regiones de memoria y **notifica solo si el hash difiere**. | **SAME70/S70/V7x**: verificación continua de integridad sin coste de CPU. |

**Regla de diseño:** en sistemas de tiempo real, el scrubbing debe ejecutarse **fuera del camino crítico**, preferiblemente por DMA y durante ventanas de holgura. Si se ejecuta por CPU, debe acotarse su WCET y priorizarse adecuadamente.

---

# PARTE VI — CAPA COMÚN DE INGENIERÍA

## VI.1 Matriz funcional transversal

| Función | x86‑64 | ARM64 Linux | Apple | RV64 | MCU objetivo |
|---|---|---|---|---|---|
| **CRC‑32 IEEE** | Folding PCLMUL | **`CRC32X`** | **`CRC32X`** | `Zbc`/`Zvbc` | RP sniffer, STM32 CRC, CRCCU, DSU |
| **CRC‑32C** | **`CRC32` SSE4.2** | **`CRC32CX`** | **`CRC32CX`** | `Zbc`/`Zvbc` | STM32 con POL programable |
| **CRC‑16‑CCITT** | Software/SIMD | Software/SIMD | Software/SIMD | Software | **RP sniffer**, STM32 CRC, HC32 CRC |
| **AES** | AES‑NI / VAES | ARMv8 AES | ARMv8 AES | Zknd/Zkne, Zvkned | STM32 CRYP |
| **GHASH/GCM** | PCLMUL/VPCLMUL | PMULL | PMULL | Zbc/Zvkg | STM32 CRYP (F7/H7) |
| **SHA‑1/256** | SHA‑NI | SHA1/SHA256 | SHA1/SHA256 | Zknh, Zvknh | STM32 HASH, RP2350 SHA‑256, SAME70 ICM |
| **SHA‑512** | SIMD / ISA reciente | FEAT_SHA512 | FEAT_SHA512 | Zknh, Zvknhb | — |
| **TRNG** | RDSEED | FEAT_RNG | Secure Enclave | Zkr | STM32 RNG, RP2350 TRNG, SAM TRNG |
| **Popcount** | POPCNT / VPOPCNTDQ | NEON `CNT`; CSSC `CNT` | NEON `CNT` | Zbb `cpop`, Zvbb `vcpop` | SWAR |
| **Bit deposit/extract** | BMI2 `PDEP/PEXT` | SVE2 `BDEP/BEXT` | NEON + SWAR | Zbkb/Zbkx | SWAR |
| **SIMD entero** | SSE→AVX‑512 | NEON / SVE2 | NEON / SME | RVV | **DSP SIMD32** (M4/M7/M33) |
| **FP64** | SSE2/AVX | FP | FP | D | STM32H7 FPU; RP2350 DCP |
| **Copia autónoma** | **DSA** | DMA del SoC | — | DMA del SoC | **RP DMA, STM32 MDMA/GPDMA, XDMAC, GPDMA LLI** |
| **Lógica de E/S determinista** | — | — | — | — | **PIO, PRU** |
| **Eventos sin CPU** | — | — | — | — | **EVSYS, AOS, PPI‑like, DMA chaining** |
| **Cripto tiempo constante** | AES‑NI/SHA‑NI (latencia fija) | AES/SHA (latencia fija) | AES/SHA (latencia fija) | **Zkt / Zvkt** | CRYP/HASH (latencia fija) |
| **Integridad de ejecución** | **CET** | **PAuth + BTI** | **PAuth + BTI** | PMP | TrustZone‑M, MPU |

## VI.2 HAL: detección, dispatch y contrato de backend

```c
/* hal_caps.h — detección en compilación */
#if defined(__x86_64__) || defined(_M_X64)
  #define HAL_ARCH_X86_64 1
  #include <immintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
  #define HAL_ARCH_ARM64 1
  #include <arm_neon.h>
  #include <arm_acle.h>
#elif defined(__riscv) && (__riscv_xlen == 64)
  #define HAL_ARCH_RV64 1
  #if defined(__riscv_vector)
    #include <riscv_vector.h>
  #endif
#elif defined(__ARM_FEATURE_DSP)
  #define HAL_ARCH_ARMV8M_DSP 1
  #include <arm_acle.h>
#else
  #define HAL_ARCH_SCALAR 1
#endif
```

**Contrato obligatorio de cada backend (para uso en producción):**

1. `hal_<op>_caps()` — capability bitmask **y evidencia** de cómo se detectó.
2. `hal_<op>_selftest()` — vectores conocidos (VI.3); si falla, se degrada al fallback y se registra el evento.
3. `hal_<op>_wcet_ns()` — presupuesto **medido**, con p50/p99/máximo.
4. Declaración explícita de **alineación**, **coherencia de caché** y **seguridad en ISR / multitarea**.
5. **Fallback escalar o SWAR siempre compilable** y cubierto por CI.

**Dispatch determinista:** la tabla de punteros se resuelve **una sola vez en `init`** y se congela. No se emplea resolución perezosa ni IFUNC en el camino crítico.

## VI.3 Validación automatizada

### Vectores de prueba conocidos (KAT)

| Función | Entrada | Resultado |
|---|---|---|
| CRC‑32 IEEE | `"123456789"` | `0xCBF43926` |
| CRC‑32C | `"123456789"` | `0xE3069283` |
| CRC‑16/CCITT‑FALSE | `"123456789"` | `0x29B1` |
| CRC‑16/XMODEM | `"123456789"` | `0x31C3` |
| SHA‑256 | `"abc"` | `BA7816BF 8F01CFEA 414140DE 5DAE2223 B00361A3 96177A9C B410FF61 F20015AD` |
| AES‑128 (FIPS‑197) | clave `000102…0F`, texto `00112233445566778899AABBCCDDEEFF` | `69C4E0D86A7B0430D8CDB78070B4C55A` |

### Inventario de host

```bash
#!/usr/bin/env bash
echo "== Plataforma =="; uname -sm
case "$(uname -s)" in
 Linux)
   grep -m1 -E 'flags|Features|isa' /proc/cpuinfo
   command -v lscpu >/dev/null && lscpu | grep -Ei 'model name|architecture|flags'
   ls /sys/bus/dsa/devices 2>/dev/null && echo "(DSA presente)"
   command -v resctrl >/dev/null && mount | grep resctrl
   ;;
 Darwin)
   for f in AdvSIMD arm.FEAT_CRC32 arm.FEAT_AES arm.FEAT_PMULL arm.FEAT_SHA256 \
            arm.FEAT_SHA512 arm.FEAT_DotProd arm.FEAT_BF16 arm.FEAT_I8MM arm.FEAT_SME; do
     printf "%-24s = %s\n" "$f" "$(sysctl -n hw.optional.$f 2>/dev/null || echo no-expuesto)"; done ;;
esac
echo "== Macros del toolchain =="
${CC:-cc} -dM -E - </dev/null | grep -Ei \
 '__(SSE4_2|AVX|AES|SHA|BMI|ARM_FEATURE|riscv)' | sort
```

### Verificación en bare‑metal
1. **ARM MCU:** leer `SCB->CPUID`, `ID_ISAR*`, `ID_PFR*`, `MVFR0/1` para confirmar DSP/FPU reales frente a los flags de compilación.
2. **Bloque CRC:** procesar `"123456789"` y comparar con el KAT; escribir `CRC_POL` para determinar si el polinomio es programable en esa línea.
3. **RP2040/RP2350:** volcar `SNIFF_CTRL`/`SNIFF_DATA` con un bloque conocido y validar el efecto de `OUT_REV`/`OUT_INV`.
4. **RISC‑V:** confirmar la cadena `-march` real del SDK y **ejecutar el test en el hardware**, no sólo compilarlo.
5. **Medición de ciclos:** `DWT->CYCCNT` (M3 en adelante), `rdtsc` (x86), `CNTVCT_EL0` (AArch64), `mcycle` (RISC‑V). Registrar **p50/p99/máximo**.
6. **Coherencia DMA:** limpieza antes de TX e invalidación después de RX (`SCB_CleanDCache_by_Addr`, `cbo.*`), verificada con patrón centinela.
7. **Cripto tiempo constante:** medir con entrada de 0s, 0xFFs y patrones aleatorios; verificar que la diferencia entre p50 y p99 es < 1%.

## VI.4 Determinismo, WCET, caché y energía

| Aspecto | Regla de ingeniería |
|---|---|
| **Presupuesto temporal** | Medir con el acelerador activo **y con carga de fondo realista** (DMA, red, otros cores). El máximo observado, no la media, define el WCET |
| **Caché** | **TCM** en Cortex‑M7/M33; **CAT** en x86; **MPAM** o cache coloring en ARM64; ventanas *no‑allocate* para DMA. Medir con el peor estado de caché (buffer frío) |
| **Predicación** | AVX‑512 `k`, SVE `svwhilelt`, RVV `vsetvl` eliminan epílogos escalares → bucles de recuento acotado |
| **Ramas** | Sustituir por selección: `csel` (ARM), `Zicond` (RISC‑V), máscaras SIMD |
| **Coprocesadores síncronos** | CORDIC, FMAC, DCP ocupan emisión: prohibidos en ISR crítica sin presupuesto asignado |
| **Contención de bus** | Limitar el tamaño de bloque DMA, usar SRAM/TCM dedicada y priorizar canales |
| **Caché** | Ventanas *no‑allocate*/*streaming* para buffers de DMA; MPU/MPU‑regiones no cacheables donde proceda |
| **Contexto FPU** | El *lazy stacking* de ARM reduce el coste de entrada a ISR; documentar el coste real medido |
| **Energía** | El ahorro real proviene de **motores autónomos + sistemas de eventos**, que permiten mantener la CPU dormida durante la operación |
| **DVFS** | En tiempo real, fijar `performance` governor. DVFS dinámico introduce jitter |
| **Host Linux** | `isolcpus`, `nohz_full`, afinidad de IRQ, governor `performance`, `SCHED_FIFO` y `mlockall` |

**Umbrales de aceptación recomendados:** latencia máxima < 200 ms; uso medio de SRAM/PSRAM < 70 %; carga de CPU < 70 % en uso intensivo; autonomía > 8 h. Cada acelerador activado se valida contra estos umbrales **con y sin offload**, y el resultado se registra en el informe de validación.

## VI.5 Resiliencia: capas de defensa

| Capa | Mecanismo | Arquitecturas |
|---|---|---|
| **Silicio** | ECC SEC‑DED + scrubbing (HW o DMA) | MCU, ARM64, x86 servidor |
| **Silicio** | Lockstep DCLS/TCLS | MCU de seguridad, RISC‑V |
| **Silicio** | ICM (integridad de memoria autónoma) | SAME70 |
| **Instrucción** | Cripto latencia fija (AES‑NI, SHA‑NI, ARM cripto) | x86, ARM64 |
| **Instrucción** | `Zkt` / `Zvkt` (tiempo constante) | RISC‑V |
| **Instrucción** | `Zicond`, predicación (sin ramas) | RISC‑V, SVE, AVX‑512 |
| **Flujo de control** | CET (IBT + Shadow Stack) | x86 |
| **Flujo de control** | PAuth + BTI | ARM64 |
| **Memoria** | MTE | ARM64 (v8.5+) |
| **Memoria** | PMP | RISC‑V |
| **Aislamiento** | TrustZone‑M, Secure Enclave | ARMv8‑M, Apple |
| **Software** | KAT + selftest + fallback validado | Todas |

## VI.6 Optimización extrema

| Técnica | Arquitectura | Efecto |
|---|---|---|
| **Multiversionado en `init`** | Todas | Elimina jitter de primer acceso |
| **Alineación a línea de caché** | Todas | Evita false sharing y divisiones de línea (`alignas(64)` en x86, `alignas(128)` en ARM) |
| **Prefetch explícito** | x86, ARM, RISC‑V | Reduce latencia de memoria en bucles predecibles |
| **Non‑temporal stores** | x86 (`MOVNTDQ`), ARM (`DC ZVA`) | Evita contaminar caché en streams grandes |
| **`CLWB` / `DC CVAP`** | x86, ARM | Persistencia explícita sin esperar al desalojo |
| **Offload selectivo a DMA/PIO** | MCU | Umbral empírico: rentable para bloques > 256 B en RP2040, > 1 KB en STM32 |
| **Software pipelining** | Todas | Solapa carga de `i+1` con cómputo de `i`; reduce WCET al eliminar burbujas de memoria |
| **Eliminación de ramas** | Todas | `csel`, `Zicond`, máscaras SIMD, predicación |
| **Dispatch resuelto en `init`** | Todas | Sin IFUNC perezoso, sin `__builtin_cpu_supports` en caliente |

---

# PARTE VII — REFERENCIAS

Los enlaces apuntan a las fuentes primarias oficiales. El identificador del documento se indica para permitir su localización si la ruta cambia.

## VII.1 x86‑64
1. **Intel 64 and IA‑32 Architectures Software Developer's Manual (SDM)** — https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html
2. **Intel Architecture Instruction Set Extensions and Future Features (ISE)** — AMX, AVX10, APX, SHA512/SM3/SM4 — https://www.intel.com/content/www/us/en/developer/tools/isa-extensions/overview.html
3. **Intel Intrinsics Guide** — https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html
4. **Intel DSA / idxd** — https://github.com/intel/idxd-driver
5. **Intel QuickAssist Technology** — https://intel.github.io/quickassist/
6. **Intel Resource Director Technology (CAT)** — https://www.intel.com/content/www/us/en/architecture-and-technology/resource-director-technology.html
7. **AMD64 Architecture Programmer's Manual, Vol. 1–5** — https://www.amd.com/en/search/documentation/hub.html
8. **AMD uProf (análisis de microarquitectura)** — https://www.amd.com/en/developer/uprof.html
9. **System V ABI — x86‑64 psABI (niveles v2/v3/v4)** — https://gitlab.com/x86-psABIs/x86-64-ABI

## VII.2 ARM64
10. **Arm Architecture Reference Manual for A‑profile (DDI 0487)** — https://developer.arm.com/documentation/ddi0487/latest
11. **Arm C Language Extensions (ACLE)** — CRC, cripto, SVE, SME — https://arm-software.github.io/acle/main/acle.html
12. **Arm Cortex‑A53 / A72 / A76 / A55 — TRM** — https://developer.arm.com/Processors/Cortex-A76
13. **Arm Neoverse N1 / N2 / V1 / V2** — https://developer.arm.com/Processors/Neoverse-N1
14. **Arm SVE/SME — documentación de programación** — https://developer.arm.com/Architectures/Scalable%20Vector%20Extensions
15. **Linux — ARM64 ELF hwcaps** — https://docs.kernel.org/arch/arm64/elf_hwcaps.html
16. **Linux — ARM64 SVE** — https://docs.kernel.org/arch/arm64/sve.html
17. **Linux — ARM64 SME** — https://docs.kernel.org/arch/arm64/sme.html
18. **Arm MPAM Specification** — https://developer.arm.com/documentation/ihi0099/latest

## VII.3 Apple
19. **Accelerate framework** — https://developer.apple.com/documentation/accelerate
20. **`sysctlbyname` y claves de capacidad de CPU** — https://developer.apple.com/documentation/kernel/1387446-sysctlbyname
21. **XNU (fuentes de las claves `hw.optional.arm.FEAT_*`)** — https://github.com/apple-oss-distributions/xnu
22. **Metal / Core ML / VideoToolbox** — https://developer.apple.com/documentation/metal · https://developer.apple.com/documentation/coreml

## VII.4 RISC‑V
23. **RISC‑V ISA Manual (Unprivileged / Privileged)** — https://github.com/riscv/riscv-isa-manual
24. **RISC‑V Bitmanip (Zba/Zbb/Zbc/Zbs/Zbkb/Zbkx)** — https://github.com/riscv/riscv-bitmanip
25. **RISC‑V Cryptography (Zk*, Zv*)** — https://github.com/riscv/riscv-crypto
26. **RISC‑V Vector Specification v1.0** — https://github.com/riscv/riscv-v-spec
27. **RVV Intrinsics** — https://github.com/riscv-non-isa/rvv-intrinsic-doc
28. **RISC‑V Profiles (RVA20/RVA22/RVA23)** — https://github.com/riscv/riscv-profiles
29. **Linux — `riscv_hwprobe`** — https://docs.kernel.org/arch/riscv/hwprobe.html
30. **T‑Head Extension Specification (XThead*, RVV 0.7.1)** — https://github.com/T-head-Semi/thead-extension-spec
31. **SpacemiT K1 / Bianbu Linux** — https://www.spacemit.com/ · https://bianbu-linux.spacemit.com/
32. **StarFive JH7110** — https://github.com/starfive-tech
33. **SiFive (U74, P550, FU740)** — https://www.sifive.com/cores/
34. **LDRA — WCET multicore para RISC‑V** — https://ldra.com/

## VII.5 Raspberry Pi / MCU
35. **RP2040 Datasheet** — SIO, interpoladores, divisor, DMA/sniffer, PIO, PWM, XIP — https://datasheets.raspberrypi.com/rp2040/rp2040-datasheet.pdf
36. **RP2350 Datasheet** — Cortex‑M33/Hazard3, DCP, SHA‑256, TRNG, QMI, HSTX, PIO — https://datasheets.raspberrypi.com/rp2350/rp2350-datasheet.pdf
37. **pico‑SDK (`hardware_dma`, `hardware_interp`, `hardware_regs`)** — https://github.com/raspberrypi/pico-sdk
38. **Hazard3 (extensiones implementadas)** — https://github.com/Wren6991/hazard3
39. **RP1 Peripherals** — https://datasheets.raspberrypi.com/rp1/rp1-peripherals.pdf
40. **BCM2712 Peripherals** — https://datasheets.raspberrypi.com/bcm2712/bcm2712-peripherals.pdf
41. **STM32 — documentación por familia (RM0090 F4, RM0410 F7, RM0433/RM0468 H7, RM0440 G4, RM0008 F1/F2, RM0351 L4)** — https://www.st.com/en/microcontrollers-microprocessors.html
42. **STM32 CORDIC y FMAC — notas de aplicación** — https://www.st.com/en/development-tools/stm32cubeg4.html
43. **Microchip SAM3X / SAMD21 / SAMD51‑E5x / SAME70 (CRCCU, ICM, TRNG, XDMAC)** — https://www.microchip.com/en-us/products/microcontrollers-and-microprocessors
44. **NXP LPC176x User Manual (GPDMA, QEI, MCPWM)** — https://www.nxp.com/products/processors-and-microcontrollers/arm-microcontrollers/general-purpose-mcus/lpc1700-cortex-m3:MC_71785
45. **HDSC/Xiaohua HC32F460 (CRC, DMA, AOS, TimerA/6/4)** — https://www.xhsc.com.cn/
46. **Microchip AVR — ATmega328P / ATmega2560 datasheets** — https://www.microchip.com/en-us/products/microcontrollers-and-microprocessors/8-bit-mcus
47. **TI AM335x Technical Reference Manual — PRU‑ICSS** — https://www.ti.com/product/AM3358
48. **TI AM263x / F29H85x — Lockstep y ECC** — https://www.ti.com/
49. **CMSIS‑Core (detección de capacidad y acceso a registros)** — https://arm-software.github.io/CMSIS_6/latest/Core/index.html
50. **CMSIS‑DSP (referencia de kernels optimizados)** — https://arm-software.github.io/CMSIS-DSP/latest/
51. **KU Leuven — RISC‑V DCLS con ECC y scrubbing** — https://www.kuleuven.be/
52. **SafeTCLS — TCLS para RISC‑V (IEEE, 2026)** — https://ieeexplore.ieee.org/

## VII.6 SBC / SoC de aplicación
53. **Rockchip (RK3566/3568/3588 — TRM, RGA, VPU)** — https://opensource.rock-chips.com/
54. **Allwinner (D1, H616/H618)** — https://linux-sunxi.org/
55. **Amlogic** — https://linux-meson.com/
56. **NXP i.MX (8M, 93)** — https://www.nxp.com/products/processors-and-microcontrollers/arm-processors/i-mx-applications-processors.html
57. **NVIDIA Jetson (Orin, Xavier)** — https://docs.nvidia.com/jetson/
58. **Ampere Altra** — https://amperecomputing.com/processors/ampere-altra
59. **AWS Graviton** — https://aws.amazon.com/ec2/graviton/
60. **Radxa Orion O6 (CIX P1)** — https://radxa.com/products/orion/o6/

---

## SÍNTESIS OPERATIVA

1. **CRC:** ARM64 y Apple ofrecen **IEEE y Castagnoli por instrucción**; x86 ofrece **Castagnoli por instrucción e IEEE por folding PCLMUL**; RISC‑V los obtiene con **`clmul`**; en MCU existen **motores autónomos** (sniffer de RP2040/RP2350, CRC de STM32, CRCCU de SAME70, DSU de SAMD21).
2. **Cripto y hash:** disponibles por instrucción en las tres arquitecturas de aplicación, con la comprobación de feature obligatoria en ARM64 y RISC‑V; en MCU, mediante CRYP/HASH (STM32), SHA‑256 (RP2350) e ICM (SAME70). **Todas las rutas de silicio tienen latencia fija o `Zkt`/`Zvkt`**, lo que las hace resistentes a ataques de canal lateral.
3. **Matemática dedicada en MCU:** CORDIC y FMAC (STM32G4 y líneas H7 equivalentes) con **modo zero‑overhead**, DCP y FPU (RP2350 en modo ARM), DSP SIMD32 en todos los Cortex‑M4/M7/M33 del conjunto.
4. **Cero ciclos de CPU reales:** DMA con encadenamiento y anillos, sniffer de RP, MDMA/XDMAC/GPDMA‑LLI, sistemas de eventos (EVSYS, AOS), PIO y PRU. En host, Intel DSA (throughput, no latencia).
5. **Determinismo:** predicación (AVX‑512 `k`, SVE, RVV) para eliminar epílogos; **TCM/CAT/MPAM/coloring** para eliminar la incertidumbre de caché; dispatch resuelto en `init`; presupuesto WCET medido con carga de fondo; coherencia de caché explícita en todo buffer compartido con DMA; DVFS fijo en tiempo real.
6. **Resiliencia:** **DCLS/TCLS** en MCU de seguridad y RISC‑V; **ECC SEC‑DED + scrubbing** por DMA; **ICM** para integridad autónoma; **CET** en x86 y **PAuth+BTI+MTE** en ARM64; **Zkt/Zvkt** en RISC‑V; **PMP** y **TrustZone‑M**; KAT + selftest + fallback validado en la HAL.
7. **Ultra alto rendimiento:** **AMX** (13.7× en GEMM BF16), **AVX10.2**, **SVE2** (MATCH/HISTCNT/PMULLB), **SME2** (latencia casi cero en CPU), **RVV 1.0** (vcompress/vrgather), **PIO** y **HSTX** (DVI 720p30 sin CPU), **SHA‑256** por DMA (RP2350), **CORDIC/FMAC** en paralelo al lazo de control.
8. **Optimización extrema:** multiversionado en `init`, alineación a línea de caché, prefetch explícito, non‑temporal stores, `CLWB`/`DC CVAP`, offload selectivo con umbrales empíricos, software pipelining, eliminación de ramas, y herramientas de WCET multicore (LDRA) para validar.

**Entregables disponibles bajo petición:** (A) HAL completa con backends por arquitectura, fallback validado y selftest integrado; (B) suite de validación automatizada con KAT, medición de ciclos y salida JSON de capacidades; (C) profundización registro a registro de una familia concreta; (D) análisis de WCET multicore para una plataforma objetivo.