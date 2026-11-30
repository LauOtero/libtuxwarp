/**
 * ultracrc.c — Ultra Fast CRC Dispatch with SIMD/HW acceleration
 * =============================================================================
 * Implementación de los algoritmos de integridad del CORE con dispatch
 * automático de hardware en tiempo de ejecución:
 *
 *   - CRC-16/CCITT-FALSE  (poly 0x1021)                       → `ultracrc_crc_i`
 *   - CRC-32/MPEG-2       (poly 0x04C11DB7)                   → `ultracrc_crc_ii`
 *   - CRC-64/ECMA-182     (poly 0x42F0E1EBA9EA3693)           → `ultracrc_crc_iii`
 *   - CRC-32/Ethernet     (poly 0x04C11DB7 reflejado)         → `ultracrc_crc_iv`
 *   - CRC-32C/Castagnoli  (poly 0x1EDC6F41 reflejado)         → `ultracrc_crc_v`
 *
 * Backends acelerados (seleccionados por `tuxrt_hwdet` en runtime):
 *   CRC-32C/Castagnoli:
 *     - `sse42`      : instrucción CRC32, multistream 3 vías         → ~20-30 GB/s
 *     - `armv8`      : instrucción CRC32 (AArch64)                   → ~25 GB/s
 *     - `vpclmul512` : AVX-512 + VPCLMULQDQ (plegado 4 vías)         → ~10-15 GB/s
 *     - `pclmul`     : PCLMULQDQ (plegado 4 vías)                    → ~5-10 GB/s
 *     - `pmull`      : PMULL (ARM64, plegado 4 vías)
 *     - `riscv_zbc`  : clmul/clmulh (plegado 4 vías)
 *     - `sw`         : slicing-by-16 (portable, fallback)
 *
 *   CRC-32/Ethernet: mismas rutas de plegado (vpclmul512/pclmul/pmull/riscv_zbc)
 *     y `sw` slicing-by-16. NOTA: CRC-32/Ethernet no tiene instrucción escalar
 *     de hardware; el plegado usa exclusivamente multiplicación carry-less.
 *
 *   CRC-32/MPEG-2 / CRC-64/ECMA-182 / CRC-16/CCITT-FALSE:
 *     - `sw`         : slicing-by-16 (portable, determinista)
 *     - `stm32_crc`  : periférico CRC de hardware en STM32 (MPEG-2)
 *
 * Constantes de plegado: derivadas por identidad algebraica del fold y validadas
 * end-to-end contra la implementación de referencia bit a bit (ver
 * `docs/informe_crc32_crc32c.md`, sección de validación).
 *
 * Diseño determinista:
 *   - Sin asignación dinámica de memoria en ningún camino.
 *   - Sin bloqueos ni esperas en el camino caliente tras la inicialización.
 *   - Tablas estáticas inicializadas una sola vez (pthread_once).
 *   - Despacho mediante carga atómica relajada (sin coste de pthread_once
 *     por llamada).
 *   - Rutas SIMD protegidas por comprobación de feature → sin SIGILL.
 *
 * Design: TRT-24 - UCRC SIMD dispatch (P1) / F1a-01
 * =============================================================================
 */

#include "ultracrc.h"
#include "hwdet.h"
#include "tuxrt_sdk.h"

#include <string.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <pthread.h>

/* =============================================================================
 * Polinomios y parámetros estándar
 * ============================================================================= */

#define CRC16_CCITT_FALSE_POLY 0x1021u
#define CRC32_MPEG2_POLY       0x04C11DB7u
#define CRC64_ECMA182_POLY     0x42F0E1EBA9EA3693ull
#define CRC32E_POLY_REFLECTED  0xEDB88320u   /* CRC-32/Ethernet (zlib)       */
#define CRC32C_POLY_REFLECTED  0x82F63B78u   /* CRC-32C/Castagnoli reflejado */

#define CRC32E_INIT   0xFFFFFFFFu
#define CRC32E_XOROUT 0xFFFFFFFFu
#define CRC32C_INIT   0xFFFFFFFFu
#define CRC32C_XOROUT 0xFFFFFFFFu

/* =============================================================================
 * Tablas estáticas (inicialización única thread-safe)
 * ============================================================================= */

static uint16_t tbl16[16][256];    /* CRC-16/CCITT-FALSE (slice-16)    */
static uint32_t tbl32[16][256];    /* CRC-32/MPEG-2     (slice-16)     */
static uint64_t tbl64[16][256];    /* CRC-64/ECMA-182   (slice-16)     */
static uint32_t tbl32e[16][256];   /* CRC-32/Ethernet   (slice-16)     */
static uint32_t tbl32c[16][256];   /* CRC-32C           (slice-16)     */

static pthread_once_t ultracrc_once = PTHREAD_ONCE_INIT;

/* =============================================================================
 * Detección de ISA en tiempo de compilación
 * ============================================================================= */

#if defined(__x86_64__)
#  include <nmmintrin.h>
#  define ULTRACRC_HAVE_X86_SSE42 1

#  if defined(__PCLMUL__)
#    include <wmmintrin.h>
#    define ULTRACRC_HAVE_X86_PCLMUL 1
#  endif

#  if defined(__AVX512F__) && defined(__VPCLMULQDQ__)
#    include <immintrin.h>
#    define ULTRACRC_HAVE_X86_VPCLMUL512 1
#  endif
#endif

#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
#  include <arm_acle.h>
#  define ULTRACRC_HAVE_ARM64_CRC 1
#endif

#if defined(__aarch64__) && defined(__ARM_FEATURE_CRYPTO)
#  include <arm_neon.h>
#  define ULTRACRC_HAVE_ARM64_PMULL 1
#endif

#if defined(__riscv) && defined(__riscv_zbc)
#  define ULTRACRC_HAVE_RISCV_ZBC 1
#endif

#if defined(STM32) && defined(HAL_CRC_MODULE_ENABLED)
#  include "stm32h7xx_hal.h"   /* ajustar a la familia STM32 concreta */
#  define ULTRACRC_HAVE_STM32_CRC 1
#endif

/* =============================================================================
 * Constantes de plegado (multiplicación carry-less)
 * -----------------------------------------------------------------------------
 * Derivadas por identidad algebraica: para el polinomio P y un desplazamiento de
 * L bytes, la constante k cumple
 *     F(clmul_term(A, k)) == advance(F(A), L)   para todo A,
 * donde F(x) es el CRC de los 16 bytes de x partiendo del registro 0.
 * Verificadas end-to-end contra la referencia bit a bit (slice-by-16).
 *
 *   k16 : avance de 16 bytes (plegado de 1 vía / merge final)
 *   k64 : avance de 64 bytes (plegado de 4 vías, stride de 64 B)
 * ============================================================================= */

#define CRC32E_K16_LO 0xAE689191u
#define CRC32E_K16_HI 0xCCAA009Eu
#define CRC32E_K64_LO 0x8F352D95u
#define CRC32E_K64_HI 0x1D9513D7u

#define CRC32C_K16_LO 0xF20C0DFEu
#define CRC32C_K16_HI 0x493C7D27u
#define CRC32C_K64_LO 0x740EEF02u
#define CRC32C_K64_HI 0x9E4ADDF8u

/* =============================================================================
 * Backend SSE4.2 multistream (3 vías) para CRC-32C — tablas de skip
 * ============================================================================= */

#if defined(ULTRACRC_HAVE_X86_SSE42)
#  define CRC32C_NGROUPS 3u
#  define CRC32C_BLOCK0  ((16u * 1024u / CRC32C_NGROUPS / 64u) * 64u)
#  define CRC32C_BLOCK1  ((4u * 1024u / CRC32C_NGROUPS / 8u) * 8u)
#  define CRC32C_BLOCK2  ((1024u / CRC32C_NGROUPS / 8u) * 8u)
#  define CRC32C_BLOCK3  64u

static uint32_t tbl32c_skip0[8][16];
static uint32_t tbl32c_skip1[8][16];
static uint32_t tbl32c_skip2[8][16];
static uint32_t tbl32c_skip3[8][16];
#endif

/* =============================================================================
 * Helpers de slicing reflected (compartidos por SW y por el plegado)
 * ============================================================================= */

/* tabla de 16 niveles, reflejada: slice-by-16 */
static uint32_t slice_reflected16(uint32_t t[16][256], uint32_t crc,
                                  const uint8_t *p, size_t n)
{
    while (n >= 16) {
        uint32_t w; memcpy(&w, p, sizeof(w));
        crc ^= w;
        crc = t[15][crc & 0xFFu]        ^ t[14][(crc >> 8) & 0xFFu]
            ^ t[13][(crc >> 16) & 0xFFu] ^ t[12][(crc >> 24) & 0xFFu]
            ^ t[11][p[4]]  ^ t[10][p[5]]  ^ t[9][p[6]]   ^ t[8][p[7]]
            ^ t[7][p[8]]   ^ t[6][p[9]]   ^ t[5][p[10]]  ^ t[4][p[11]]
            ^ t[3][p[12]]  ^ t[2][p[13]]  ^ t[1][p[14]]  ^ t[0][p[15]];
        p += 16; n -= 16;
    }
    while (n > 0) {
        crc = (crc >> 8) ^ t[0][(crc ^ *p) & 0xFFu];
        p++; n--;
    }
    return crc;
}

static uint32_t crc32e_sw(uint32_t crc, const uint8_t *data, size_t len)
{
    return slice_reflected16(tbl32e, crc, data, len);
}

static uint32_t crc32c_sw(uint32_t crc, const uint8_t *data, size_t len)
{
    return slice_reflected16(tbl32c, crc, data, len);
}

/* =============================================================================
 * Backend software para CRC-16/CCITT-FALSE, CRC-32/MPEG-2 y CRC-64/ECMA-182
 * ============================================================================= */

static uint16_t crc16_sw(uint16_t crc, const uint8_t *data, size_t len)
{
    /* slicing-by-16 (no reflejado, MSB-first): 16 bytes por iteración. */
    while (len >= 16) {
        uint16_t c = (uint16_t)(crc ^ ((uint16_t)data[0] << 8) ^ (uint16_t)data[1]);
        crc = (uint16_t)(tbl16[15][(c >> 8) & 0xFFu] ^ tbl16[14][c & 0xFFu]
                       ^ tbl16[13][data[2]]  ^ tbl16[12][data[3]]
                       ^ tbl16[11][data[4]]  ^ tbl16[10][data[5]]
                       ^ tbl16[9][data[6]]   ^ tbl16[8][data[7]]
                       ^ tbl16[7][data[8]]   ^ tbl16[6][data[9]]
                       ^ tbl16[5][data[10]]  ^ tbl16[4][data[11]]
                       ^ tbl16[3][data[12]]  ^ tbl16[2][data[13]]
                       ^ tbl16[1][data[14]]  ^ tbl16[0][data[15]]);
        data += 16; len -= 16;
    }
    while (len > 0) {
        crc = (uint16_t)((crc << 8) ^ tbl16[0][((crc >> 8) ^ data[0]) & 0xFFu]);
        data++; len--;
    }
    return crc;
}

static uint32_t crc32_mpeg2_sw(uint32_t crc, const uint8_t *data, size_t len)
{
    /* slicing-by-16 (no reflejado, MSB-first): 16 bytes por iteración. */
    while (len >= 16) {
        uint32_t w = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16)
                   | ((uint32_t)data[2] << 8)  | (uint32_t)data[3];
        crc ^= w;
        crc = tbl32[15][(crc >> 24) & 0xFFu] ^ tbl32[14][(crc >> 16) & 0xFFu]
            ^ tbl32[13][(crc >> 8) & 0xFFu]  ^ tbl32[12][crc & 0xFFu]
            ^ tbl32[11][data[4]]  ^ tbl32[10][data[5]]
            ^ tbl32[9][data[6]]   ^ tbl32[8][data[7]]
            ^ tbl32[7][data[8]]   ^ tbl32[6][data[9]]
            ^ tbl32[5][data[10]]  ^ tbl32[4][data[11]]
            ^ tbl32[3][data[12]]  ^ tbl32[2][data[13]]
            ^ tbl32[1][data[14]]  ^ tbl32[0][data[15]];
        data += 16; len -= 16;
    }
    while (len > 0) {
        crc = (crc << 8) ^ tbl32[0][((crc >> 24) ^ *data) & 0xFFu];
        data++; len--;
    }
    return crc;
}

static uint64_t crc64_ecma_sw(uint64_t crc, const uint8_t *data, size_t len)
{
    /* slicing-by-16 (no reflejado, MSB-first): 16 bytes por iteración. */
    while (len >= 16) {
        uint64_t w = ((uint64_t)data[0] << 56) | ((uint64_t)data[1] << 48)
                   | ((uint64_t)data[2] << 40) | ((uint64_t)data[3] << 32)
                   | ((uint64_t)data[4] << 24) | ((uint64_t)data[5] << 16)
                   | ((uint64_t)data[6] << 8)  | (uint64_t)data[7];
        uint64_t c = crc ^ w;
        crc = tbl64[15][(c >> 56) & 0xFFu] ^ tbl64[14][(c >> 48) & 0xFFu]
            ^ tbl64[13][(c >> 40) & 0xFFu] ^ tbl64[12][(c >> 32) & 0xFFu]
            ^ tbl64[11][(c >> 24) & 0xFFu] ^ tbl64[10][(c >> 16) & 0xFFu]
            ^ tbl64[9][(c >> 8) & 0xFFu]   ^ tbl64[8][c & 0xFFu]
            ^ tbl64[7][data[8]]  ^ tbl64[6][data[9]]
            ^ tbl64[5][data[10]] ^ tbl64[4][data[11]]
            ^ tbl64[3][data[12]] ^ tbl64[2][data[13]]
            ^ tbl64[1][data[14]] ^ tbl64[0][data[15]];
        data += 16; len -= 16;
    }
    while (len > 0) {
        crc = (crc << 8) ^ tbl64[0][((crc >> 56) ^ *data) & 0xFFu];
        data++; len--;
    }
    return crc;
}

/* =============================================================================
 * Generación de tablas
 * ============================================================================= */

static uint32_t crc32c_advance_bytes(uint32_t crc, size_t n)
{
    while (n-- > 0)
        crc = (crc >> 8) ^ tbl32c[0][crc & 0xFFu];
    return crc;
}

#if defined(ULTRACRC_HAVE_X86_SSE42)
static void crc32c_build_skip_table(uint32_t tab[8][16], size_t n)
{
    uint32_t bitval[32];
    for (int j = 0; j < 32; j++)
        bitval[j] = crc32c_advance_bytes(1u << j, n);
    for (int i = 0; i < 8; i++)
        for (int v = 0; v < 16; v++) {
            uint32_t acc = 0;
            for (int b = 0; b < 4; b++)
                if (v & (1 << b)) acc ^= bitval[4 * i + b];
            tab[i][v] = acc;
        }
}

/* Avanza un registro CRC-32C `blk` bytes en cero usando la tabla de saltos por
 * nibbles. Gracias a la linealidad GF(2) del CRC: advance(crc, blk) =
 * XOR sobre los nibbles de crc de la contribución tab[i][nibble]. */
static inline uint32_t crc32c_skip(uint32_t crc, uint32_t tab[8][16])
{
    uint32_t r = 0;
    for (int i = 0; i < 8; i++)
        r ^= tab[i][(crc >> (4 * i)) & 0xFu];
    return r;
}
#endif

/* Construye una tabla reflected de 16 niveles a partir del polinomio reflejado. */
static void build_reflected16(uint32_t t[16][256], uint32_t poly)
{
    for (uint32_t i = 0; i < 256u; i++) {
        uint32_t c = i;
        for (int b = 0; b < 8; b++)
            c = (c & 1u) ? ((c >> 1) ^ poly) : (c >> 1);
        t[0][i] = c;
    }
    for (int k = 1; k < 16; k++)
        for (uint32_t i = 0; i < 256u; i++) {
            uint32_t prev = t[k - 1][i];
            t[k][i] = (prev >> 8) ^ t[0][prev & 0xFFu];
        }
}

static void ultracrc_build_tables(void)
{
    /* CRC-16/CCITT-FALSE (no reflejado, slice-16) */
    for (uint32_t i = 0; i < 256u; i++) {
        uint16_t c = (uint16_t)(i << 8);
        for (int b = 0; b < 8; b++)
            c = (c & 0x8000u) ? (uint16_t)((c << 1) ^ CRC16_CCITT_FALSE_POLY)
                              : (uint16_t)(c << 1);
        tbl16[0][i] = c;
    }
    for (int k = 1; k < 16; k++)
        for (uint32_t i = 0; i < 256u; i++) {
            uint16_t prev = tbl16[k - 1][i];
            tbl16[k][i] = (uint16_t)((prev << 8) ^ tbl16[0][(prev >> 8) & 0xFFu]);
        }

    /* CRC-32/MPEG-2 (no reflejado, slice-16) */
    for (uint32_t i = 0; i < 256u; i++) {
        uint32_t c = i << 24;
        for (int b = 0; b < 8; b++)
            c = (c & 0x80000000u) ? ((c << 1) ^ CRC32_MPEG2_POLY) : (c << 1);
        tbl32[0][i] = c;
    }
    for (int k = 1; k < 16; k++)
        for (uint32_t i = 0; i < 256u; i++) {
            uint32_t prev = tbl32[k - 1][i];
            tbl32[k][i] = (prev << 8) ^ tbl32[0][(prev >> 24) & 0xFFu];
        }

    /* CRC-64/ECMA-182 (no reflejado, slice-16) */
    for (uint32_t i = 0; i < 256u; i++) {
        uint64_t c = (uint64_t)i << 56;
        for (int b = 0; b < 8; b++)
            c = (c & 0x8000000000000000ull) ? ((c << 1) ^ CRC64_ECMA182_POLY) : (c << 1);
        tbl64[0][i] = c;
    }
    for (int k = 1; k < 16; k++)
        for (uint32_t i = 0; i < 256u; i++) {
            uint64_t prev = tbl64[k - 1][i];
            tbl64[k][i] = (prev << 8) ^ tbl64[0][(prev >> 56) & 0xFFu];
        }

    /* CRC-32/Ethernet (reflejado) y CRC-32C/Castagnoli (reflejado) */
    build_reflected16(tbl32e, CRC32E_POLY_REFLECTED);
    build_reflected16(tbl32c, CRC32C_POLY_REFLECTED);

#if defined(ULTRACRC_HAVE_X86_SSE42)
    crc32c_build_skip_table(tbl32c_skip0, CRC32C_BLOCK0);
    crc32c_build_skip_table(tbl32c_skip1, CRC32C_BLOCK1);
    crc32c_build_skip_table(tbl32c_skip2, CRC32C_BLOCK2);
    crc32c_build_skip_table(tbl32c_skip3, CRC32C_BLOCK3);
#endif
}

/* =============================================================================
 * Backend x86-64 SSE4.2 para CRC-32C (multistream 3 vías)
 * ============================================================================= */

#if defined(ULTRACRC_HAVE_X86_SSE42)
static __attribute__((target("sse4.2")))
uint32_t crc32c_sse42(uint32_t crc, const uint8_t *data, size_t len)
{
    const uint8_t *p = data, *e = data + len;
    uint32_t l = crc;

    static const size_t blks[4] = { CRC32C_BLOCK0, CRC32C_BLOCK1,
                                     CRC32C_BLOCK2, CRC32C_BLOCK3 };
    static uint32_t (*const tabs[4])[16] = { tbl32c_skip0, tbl32c_skip1,
                                              tbl32c_skip2, tbl32c_skip3 };

    for (int tier = 0; tier < 4; tier++) {
        const size_t blk = blks[tier];
        uint32_t (*tab)[16] = tabs[tier];
        while ((size_t)(e - p) >= (size_t)CRC32C_NGROUPS * blk) {
            uint32_t l1 = 0, l2 = 0;
            const uint8_t *p1 = p + blk, *p2 = p + 2 * blk;
            size_t i = 0;
            for (; i + 64 <= blk; i += 64)
                for (int k = 0; k < 8; k++) {
                    uint64_t v0, v1, v2;
                    memcpy(&v0, p + i + 8*k, 8);
                    memcpy(&v1, p1 + i + 8*k, 8);
                    memcpy(&v2, p2 + i + 8*k, 8);
                    l  = (uint32_t)_mm_crc32_u64(l, v0);
                    l1 = (uint32_t)_mm_crc32_u64(l1, v1);
                    l2 = (uint32_t)_mm_crc32_u64(l2, v2);
                }
            for (; i < blk; i += 8) {
                uint64_t v0, v1, v2;
                memcpy(&v0, p + i, 8); memcpy(&v1, p1 + i, 8); memcpy(&v2, p2 + i, 8);
                l  = (uint32_t)_mm_crc32_u64(l, v0);
                l1 = (uint32_t)_mm_crc32_u64(l1, v1);
                l2 = (uint32_t)_mm_crc32_u64(l2, v2);
            }
            l = crc32c_skip(l, tab) ^ l1;
            l = crc32c_skip(l, tab) ^ l2;
            p += (size_t)CRC32C_NGROUPS * blk;
        }
    }
    while ((size_t)(e - p) >= 32) {
        uint64_t v0, v1, v2, v3;
        memcpy(&v0, p, 8); memcpy(&v1, p + 8, 8);
        memcpy(&v2, p + 16, 8); memcpy(&v3, p + 24, 8);
        l = (uint32_t)_mm_crc32_u64(l, v0);
        l = (uint32_t)_mm_crc32_u64(l, v1);
        l = (uint32_t)_mm_crc32_u64(l, v2);
        l = (uint32_t)_mm_crc32_u64(l, v3);
        p += 32;
    }
    while ((size_t)(e - p) >= 8) {
        uint64_t v; memcpy(&v, p, 8);
        l = (uint32_t)_mm_crc32_u64(l, v); p += 8;
    }
    if ((size_t)(e - p) >= 4) {
        uint32_t v; memcpy(&v, p, 4);
        l = _mm_crc32_u32(l, v); p += 4;
    }
    while (p != e) l = _mm_crc32_u8(l, *p++);
    return l;
}
#endif

/* =============================================================================
 * Plegado genérico reflected (4 vías / 64 B por iteración)
 * -----------------------------------------------------------------------------
 * La semántica es de registro (sin inversión inicial/final): `crc` de entrada y
 * de salida es el registro del CRC. F(x) = slice_reflected16(tbl, 0, 16 bytes).
 * ============================================================================= */

#if defined(ULTRACRC_HAVE_X86_PCLMUL)
static inline __m128i pclmul_foldstep(__m128i x, __m128i k, __m128i d)
{
    return _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x, k, 0x00),
                                       _mm_clmulepi64_si128(x, k, 0x11)), d);
}

static __attribute__((target("pclmul,sse2,sse4.1")))
uint32_t crc32_pclmul_g(uint32_t crc, const uint8_t *data, size_t len,
                        uint32_t (*tbl)[256],
                        uint64_t k16lo, uint64_t k16hi, uint64_t k64lo, uint64_t k64hi)
{
    const uint8_t *p = data;
    uint32_t c = crc;

    if (len >= 64) {
        const __m128i k  = _mm_set_epi64x((long long)k16hi, (long long)k16lo);
        const __m128i kL = _mm_set_epi64x((long long)k64hi, (long long)k64lo);
        __m128i x0 = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(p +  0)),
                                   _mm_cvtsi32_si128((int)c));
        __m128i x1 = _mm_loadu_si128((const __m128i *)(p + 16));
        __m128i x2 = _mm_loadu_si128((const __m128i *)(p + 32));
        __m128i x3 = _mm_loadu_si128((const __m128i *)(p + 48));
        p += 64; len -= 64;
        while (len >= 64) {
            x0 = pclmul_foldstep(x0, kL, _mm_loadu_si128((const __m128i *)(p +  0)));
            x1 = pclmul_foldstep(x1, kL, _mm_loadu_si128((const __m128i *)(p + 16)));
            x2 = pclmul_foldstep(x2, kL, _mm_loadu_si128((const __m128i *)(p + 32)));
            x3 = pclmul_foldstep(x3, kL, _mm_loadu_si128((const __m128i *)(p + 48)));
            p += 64; len -= 64;
        }
        const __m128i z = _mm_setzero_si128();
        x0 = pclmul_foldstep(x0, k, z);
        x0 = pclmul_foldstep(x0, k, z);
        x0 = pclmul_foldstep(x0, k, z);
        x1 = pclmul_foldstep(x1, k, z);
        x1 = pclmul_foldstep(x1, k, z);
        x2 = pclmul_foldstep(x2, k, z);
        __m128i r = _mm_xor_si128(_mm_xor_si128(x0, x1), _mm_xor_si128(x2, x3));
        uint8_t b[16]; _mm_storeu_si128((__m128i *)b, r);
        c = slice_reflected16(tbl, 0u, b, 16);
    } else if (len >= 16) {
        const __m128i k = _mm_set_epi64x((long long)k16hi, (long long)k16lo);
        __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i *)p),
                                  _mm_cvtsi32_si128((int)c));
        p += 16; len -= 16;
        while (len >= 16) {
            x = pclmul_foldstep(x, k, _mm_loadu_si128((const __m128i *)p));
            p += 16; len -= 16;
        }
        uint8_t b[16]; _mm_storeu_si128((__m128i *)b, x);
        c = slice_reflected16(tbl, 0u, b, 16);
    }
    return slice_reflected16(tbl, c, p, len);
}

static uint32_t crc32e_pclmul(uint32_t crc, const uint8_t *d, size_t n)
{
    return crc32_pclmul_g(crc, d, n, tbl32e,
                          CRC32E_K16_LO, CRC32E_K16_HI, CRC32E_K64_LO, CRC32E_K64_HI);
}
static uint32_t crc32c_pclmul(uint32_t crc, const uint8_t *d, size_t n)
{
    return crc32_pclmul_g(crc, d, n, tbl32c,
                          CRC32C_K16_LO, CRC32C_K16_HI, CRC32C_K64_LO, CRC32C_K64_HI);
}
#endif

/* =============================================================================
 * Plegado AVX-512 + VPCLMULQDQ (4 carriles de 128 bits = 64 B por iteración)
 * ============================================================================= */

#if defined(ULTRACRC_HAVE_X86_VPCLMUL512)
static __attribute__((target("avx512f,vpclmulqdq,pclmul,sse4.1,sse2")))
uint32_t crc32_vpclmul512_g(uint32_t crc, const uint8_t *data, size_t len,
                            uint32_t (*tbl)[256],
                            uint64_t k16lo, uint64_t k16hi, uint64_t k64lo, uint64_t k64hi)
{
    const uint8_t *p = data;
    uint32_t c = crc;

    if (len >= 64) {
        const __m512i kL = _mm512_set_epi64((long long)k64hi, (long long)k64lo,
                                            (long long)k64hi, (long long)k64lo,
                                            (long long)k64hi, (long long)k64lo,
                                            (long long)k64hi, (long long)k64lo);
        __m512i x = _mm512_xor_si512(_mm512_loadu_si512((const void *)p),
                                     _mm512_castsi128_si512(_mm_cvtsi32_si128((int)c)));
        p += 64; len -= 64;
        while (len >= 64) {
            __m512i t = _mm512_xor_si512(_mm512_clmulepi64_epi128(x, kL, 0x00),
                                         _mm512_clmulepi64_epi128(x, kL, 0x11));
            x = _mm512_xor_si512(t, _mm512_loadu_si512((const void *)p));
            p += 64; len -= 64;
        }
        __m128i x0 = _mm512_extracti32x4_epi32(x, 0);
        __m128i x1 = _mm512_extracti32x4_epi32(x, 1);
        __m128i x2 = _mm512_extracti32x4_epi32(x, 2);
        __m128i x3 = _mm512_extracti32x4_epi32(x, 3);
        const __m128i k = _mm_set_epi64x((long long)k16hi, (long long)k16lo);
        const __m128i z = _mm_setzero_si128();
        x0 = pclmul_foldstep(x0, k, z);
        x0 = pclmul_foldstep(x0, k, z);
        x0 = pclmul_foldstep(x0, k, z);
        x1 = pclmul_foldstep(x1, k, z);
        x1 = pclmul_foldstep(x1, k, z);
        x2 = pclmul_foldstep(x2, k, z);
        __m128i r = _mm_xor_si128(_mm_xor_si128(x0, x1), _mm_xor_si128(x2, x3));
        uint8_t b[16]; _mm_storeu_si128((__m128i *)b, r);
        c = slice_reflected16(tbl, 0u, b, 16);
    } else if (len >= 16) {
        const __m128i k = _mm_set_epi64x((long long)k16hi, (long long)k16lo);
        __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i *)p),
                                  _mm_cvtsi32_si128((int)c));
        p += 16; len -= 16;
        while (len >= 16) {
            x = pclmul_foldstep(x, k, _mm_loadu_si128((const __m128i *)p));
            p += 16; len -= 16;
        }
        uint8_t b[16]; _mm_storeu_si128((__m128i *)b, x);
        c = slice_reflected16(tbl, 0u, b, 16);
    }
    return slice_reflected16(tbl, c, p, len);
}

static uint32_t crc32e_vpclmul512(uint32_t crc, const uint8_t *d, size_t n)
{
    return crc32_vpclmul512_g(crc, d, n, tbl32e,
                              CRC32E_K16_LO, CRC32E_K16_HI, CRC32E_K64_LO, CRC32E_K64_HI);
}
static uint32_t crc32c_vpclmul512(uint32_t crc, const uint8_t *d, size_t n)
{
    return crc32_vpclmul512_g(crc, d, n, tbl32c,
                              CRC32C_K16_LO, CRC32C_K16_HI, CRC32C_K64_LO, CRC32C_K64_HI);
}
#endif

/* =============================================================================
 * Backend ARM64: instrucción CRC32 (CRC-32C) y PMULL (plegado)
 * ============================================================================= */

#if defined(ULTRACRC_HAVE_ARM64_CRC)
static uint32_t crc32c_armv8(uint32_t crc, const uint8_t *data, size_t len)
{
    while (len >= 8) {
        uint64_t v; memcpy(&v, data, 8);
        crc = __crc32cd(crc, v);
        data += 8; len -= 8;
    }
    if (len >= 4) { uint32_t v; memcpy(&v, data, 4); crc = __crc32cw(crc, v); data += 4; len -= 4; }
    while (len > 0) { crc = __crc32cb(crc, *data++); len--; }
    return crc;
}
#endif

#if defined(ULTRACRC_HAVE_ARM64_PMULL)
static inline uint64x2_t pmull_foldstep(uint64x2_t x, uint64x2_t k, uint64x2_t d)
{
    uint64x2_t lo = vmull_p64(vget_low_u64(x),  vget_low_u64(k));
    uint64x2_t hi = vmull_p64(vget_high_u64(x), vget_high_u64(k));
    return veorq_u64(veorq_u64(lo, hi), d);
}

static uint32_t crc32_pmull_g(uint32_t crc, const uint8_t *data, size_t len,
                              uint32_t (*tbl)[256],
                              uint64_t k16lo, uint64_t k16hi, uint64_t k64lo, uint64_t k64hi)
{
    const uint8_t *p = data;
    uint32_t c = crc;

    if (len >= 64) {
        const uint64x2_t k  = vcombine_u64(vcreate_u64(k16lo), vcreate_u64(k16hi));
        const uint64x2_t kL = vcombine_u64(vcreate_u64(k64lo), vcreate_u64(k64hi));
        uint64x2_t x0 = veorq_u64(vld1q_u64((const uint64_t *)(p +  0)),
                                  vsetq_lane_u64((uint64_t)c, vdupq_n_u64(0), 0));
        uint64x2_t x1 = vld1q_u64((const uint64_t *)(p + 16));
        uint64x2_t x2 = vld1q_u64((const uint64_t *)(p + 32));
        uint64x2_t x3 = vld1q_u64((const uint64_t *)(p + 48));
        p += 64; len -= 64;
        while (len >= 64) {
            x0 = pmull_foldstep(x0, kL, vld1q_u64((const uint64_t *)(p +  0)));
            x1 = pmull_foldstep(x1, kL, vld1q_u64((const uint64_t *)(p + 16)));
            x2 = pmull_foldstep(x2, kL, vld1q_u64((const uint64_t *)(p + 32)));
            x3 = pmull_foldstep(x3, kL, vld1q_u64((const uint64_t *)(p + 48)));
            p += 64; len -= 64;
        }
        const uint64x2_t z = vdupq_n_u64(0);
        x0 = pmull_foldstep(x0, k, z);
        x0 = pmull_foldstep(x0, k, z);
        x0 = pmull_foldstep(x0, k, z);
        x1 = pmull_foldstep(x1, k, z);
        x1 = pmull_foldstep(x1, k, z);
        x2 = pmull_foldstep(x2, k, z);
        uint64x2_t r = veorq_u64(veorq_u64(x0, x1), veorq_u64(x2, x3));
        uint8_t b[16]; vst1q_u8(b, vreinterpretq_u8_u64(r));
        c = slice_reflected16(tbl, 0u, b, 16);
    } else if (len >= 16) {
        const uint64x2_t k = vcombine_u64(vcreate_u64(k16lo), vcreate_u64(k16hi));
        uint64x2_t x = veorq_u64(vld1q_u64((const uint64_t *)p),
                                 vsetq_lane_u64((uint64_t)c, vdupq_n_u64(0), 0));
        p += 16; len -= 16;
        while (len >= 16) {
            x = pmull_foldstep(x, k, vld1q_u64((const uint64_t *)p));
            p += 16; len -= 16;
        }
        uint8_t b[16]; vst1q_u8(b, vreinterpretq_u8_u64(x));
        c = slice_reflected16(tbl, 0u, b, 16);
    }
    return slice_reflected16(tbl, c, p, len);
}

static uint32_t crc32e_pmull(uint32_t crc, const uint8_t *d, size_t n)
{
    return crc32_pmull_g(crc, d, n, tbl32e,
                         CRC32E_K16_LO, CRC32E_K16_HI, CRC32E_K64_LO, CRC32E_K64_HI);
}
static uint32_t crc32c_pmull(uint32_t crc, const uint8_t *d, size_t n)
{
    return crc32_pmull_g(crc, d, n, tbl32c,
                         CRC32C_K16_LO, CRC32C_K16_HI, CRC32C_K64_LO, CRC32C_K64_HI);
}
#endif

/* =============================================================================
 * Backend RISC-V Zbc (clmul/clmulh) — plegado 128 bits emulado sobre 64 bits
 * ============================================================================= */

#if defined(ULTRACRC_HAVE_RISCV_ZBC)
typedef struct { uint64_t lo, hi; } ultracrc_u128;

static inline uint64_t riscv_clmul(uint64_t a, uint64_t b)
{
    uint64_t r;
    __asm__ volatile("clmul %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
}
static inline uint64_t riscv_clmulh(uint64_t a, uint64_t b)
{
    uint64_t r;
    __asm__ volatile("clmulh %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
}
static inline ultracrc_u128 clmul_u128(uint64_t a, uint64_t b)
{
    ultracrc_u128 r;
    r.lo = riscv_clmul(a, b);
    r.hi = riscv_clmulh(a, b);
    return r;
}
static inline ultracrc_u128 xor_u128(ultracrc_u128 a, ultracrc_u128 b)
{
    ultracrc_u128 r; r.lo = a.lo ^ b.lo; r.hi = a.hi ^ b.hi; return r;
}
static inline ultracrc_u128 foldstep_u128(ultracrc_u128 x, ultracrc_u128 k, ultracrc_u128 d)
{
    return xor_u128(xor_u128(clmul_u128(x.lo, k.lo), clmul_u128(x.hi, k.hi)), d);
}
static inline ultracrc_u128 load_u128(const uint8_t *p)
{
    ultracrc_u128 r;
    memcpy(&r.lo, p, 8);
    memcpy(&r.hi, p + 8, 8);
    return r;
}
static inline ultracrc_u128 zero_u128(void)
{
    ultracrc_u128 r; r.lo = 0; r.hi = 0; return r;
}
static inline void store_u128(uint8_t *p, ultracrc_u128 v)
{
    memcpy(p, &v.lo, 8);
    memcpy(p + 8, &v.hi, 8);
}

static uint32_t crc32_zbc_g(uint32_t crc, const uint8_t *data, size_t len,
                            uint32_t (*tbl)[256],
                            uint64_t k16lo, uint64_t k16hi, uint64_t k64lo, uint64_t k64hi)
{
    const uint8_t *p = data;
    uint32_t c = crc;

    if (len >= 64) {
        const ultracrc_u128 k  = { k16lo, k16hi };
        const ultracrc_u128 kL = { k64lo, k64hi };
        ultracrc_u128 x0 = load_u128(p +  0); x0.lo ^= (uint64_t)c;
        ultracrc_u128 x1 = load_u128(p + 16);
        ultracrc_u128 x2 = load_u128(p + 32);
        ultracrc_u128 x3 = load_u128(p + 48);
        p += 64; len -= 64;
        while (len >= 64) {
            x0 = foldstep_u128(x0, kL, load_u128(p +  0));
            x1 = foldstep_u128(x1, kL, load_u128(p + 16));
            x2 = foldstep_u128(x2, kL, load_u128(p + 32));
            x3 = foldstep_u128(x3, kL, load_u128(p + 48));
            p += 64; len -= 64;
        }
        const ultracrc_u128 z = zero_u128();
        x0 = foldstep_u128(x0, k, z);
        x0 = foldstep_u128(x0, k, z);
        x0 = foldstep_u128(x0, k, z);
        x1 = foldstep_u128(x1, k, z);
        x1 = foldstep_u128(x1, k, z);
        x2 = foldstep_u128(x2, k, z);
        ultracrc_u128 r = xor_u128(xor_u128(x0, x1), xor_u128(x2, x3));
        uint8_t b[16]; store_u128(b, r);
        c = slice_reflected16(tbl, 0u, b, 16);
    } else if (len >= 16) {
        const ultracrc_u128 k = { k16lo, k16hi };
        ultracrc_u128 x = load_u128(p); x.lo ^= (uint64_t)c;
        p += 16; len -= 16;
        while (len >= 16) {
            x = foldstep_u128(x, k, load_u128(p));
            p += 16; len -= 16;
        }
        uint8_t b[16]; store_u128(b, x);
        c = slice_reflected16(tbl, 0u, b, 16);
    }
    return slice_reflected16(tbl, c, p, len);
}

static uint32_t crc32e_zbc(uint32_t crc, const uint8_t *d, size_t n)
{
    return crc32_zbc_g(crc, d, n, tbl32e,
                       CRC32E_K16_LO, CRC32E_K16_HI, CRC32E_K64_LO, CRC32E_K64_HI);
}
static uint32_t crc32c_zbc(uint32_t crc, const uint8_t *d, size_t n)
{
    return crc32_zbc_g(crc, d, n, tbl32c,
                       CRC32C_K16_LO, CRC32C_K16_HI, CRC32C_K64_LO, CRC32C_K64_HI);
}
#endif

/* =============================================================================
 * Backend STM32: periférico CRC hardware (CRC-32/MPEG-2, no reflejado)
 * ============================================================================= */

#if defined(ULTRACRC_HAVE_STM32_CRC)
static uint32_t crc32_mpeg2_stm32(uint32_t crc, const uint8_t *data, size_t len)
{
    /* Poly 0x04C11DB7, no reflejado: coincide con el periférico CRC por defecto.
     * Se asume reloj y periférico ya inicializados. */
    CRC->CR = CRC_CR_RESET;
    CRC->INIT = crc;
    size_t nwords = len / 4;
    for (size_t i = 0; i < nwords; i++) {
        uint32_t w;
        memcpy(&w, data + i * 4, 4);
        CRC->DR = w;
    }
    uint32_t res = CRC->DR;
    size_t rem = len % 4;
    if (rem) res = crc32_mpeg2_sw(res, data + nwords * 4, rem);
    return res;
}
#endif

/* =============================================================================
 * Despacho en tiempo de ejecución (functable)
 * ============================================================================= */

typedef uint16_t (*crc16_impl_t)(uint16_t, const uint8_t*, size_t);
typedef uint32_t (*crc32_impl_t)(uint32_t, const uint8_t*, size_t);
typedef uint64_t (*crc64_impl_t)(uint64_t, const uint8_t*, size_t);

static _Atomic(crc16_impl_t)  crc16_impl       = NULL;
static _Atomic(crc32_impl_t)  crc32_mpeg2_impl = NULL;
static _Atomic(crc64_impl_t)  crc64_ecma_impl  = NULL;
static _Atomic(crc32_impl_t)  crc32e_impl      = NULL;
static _Atomic(crc32_impl_t)  crc32c_impl      = NULL;

static const char *crc16_backend_name       = "sw";
static const char *crc32_mpeg2_backend_name = "sw";
static const char *crc64_ecma_backend_name  = "sw";
static const char *crc32e_backend_name      = "sw";
static const char *crc32c_backend_name      = "sw";

static void ultracrc_global_init(void)
{
    ultracrc_build_tables();

    /* --- CRC-16/CCITT-FALSE --- */
    atomic_store_explicit(&crc16_impl, crc16_sw, memory_order_relaxed);

    /* --- CRC-32/MPEG-2 --- */
    atomic_store_explicit(&crc32_mpeg2_impl, crc32_mpeg2_sw, memory_order_relaxed);
#if defined(ULTRACRC_HAVE_STM32_CRC)
    atomic_store_explicit(&crc32_mpeg2_impl, crc32_mpeg2_stm32, memory_order_relaxed);
    crc32_mpeg2_backend_name = "stm32_crc";
#endif

    /* --- CRC-64/ECMA-182 --- */
    atomic_store_explicit(&crc64_ecma_impl, crc64_ecma_sw, memory_order_relaxed);

    /* --- CRC-32/Ethernet --- */
    atomic_store_explicit(&crc32e_impl, crc32e_sw, memory_order_relaxed);
    crc32e_backend_name = "sw";
#if defined(ULTRACRC_HAVE_X86_VPCLMUL512)
    if (tuxrt_hwdet_has_feature(TUXRT_FEAT_AVX512F) &&
        tuxrt_hwdet_has_feature(TUXRT_FEAT_PCLMUL)) {
        atomic_store_explicit(&crc32e_impl, crc32e_vpclmul512, memory_order_relaxed);
        crc32e_backend_name = "vpclmul512";
    } else
#endif
#if defined(ULTRACRC_HAVE_X86_PCLMUL)
    if (tuxrt_hwdet_has_feature(TUXRT_FEAT_PCLMUL)) {
        atomic_store_explicit(&crc32e_impl, crc32e_pclmul, memory_order_relaxed);
        crc32e_backend_name = "pclmul";
    } else
#endif
#if defined(ULTRACRC_HAVE_ARM64_PMULL)
    if (tuxrt_hwdet_has_feature(TUXRT_FEAT_PCLMUL)) {
        atomic_store_explicit(&crc32e_impl, crc32e_pmull, memory_order_relaxed);
        crc32e_backend_name = "pmull";
    } else
#endif
#if defined(ULTRACRC_HAVE_RISCV_ZBC)
    {
        atomic_store_explicit(&crc32e_impl, crc32e_zbc, memory_order_relaxed);
        crc32e_backend_name = "riscv_zbc";
    } else
#endif
    { /* fallback sw ya establecido */ }

    /* --- CRC-32C/Castagnoli --- */
    atomic_store_explicit(&crc32c_impl, crc32c_sw, memory_order_relaxed);
    crc32c_backend_name = "sw";
#if defined(ULTRACRC_HAVE_X86_SSE42)
    if (tuxrt_hwdet_has_feature(TUXRT_FEAT_SSE42)) {
        atomic_store_explicit(&crc32c_impl, crc32c_sse42, memory_order_relaxed);
        crc32c_backend_name = "sse42";
    } else
#endif
#if defined(ULTRACRC_HAVE_ARM64_CRC)
    if (tuxrt_hwdet_has_feature(TUXRT_FEAT_ARMV8_CRC)) {
        atomic_store_explicit(&crc32c_impl, crc32c_armv8, memory_order_relaxed);
        crc32c_backend_name = "armv8";
    } else
#endif
#if defined(ULTRACRC_HAVE_X86_VPCLMUL512)
    if (tuxrt_hwdet_has_feature(TUXRT_FEAT_AVX512F) &&
        tuxrt_hwdet_has_feature(TUXRT_FEAT_PCLMUL)) {
        atomic_store_explicit(&crc32c_impl, crc32c_vpclmul512, memory_order_relaxed);
        crc32c_backend_name = "vpclmul512";
    } else
#endif
#if defined(ULTRACRC_HAVE_X86_PCLMUL)
    if (tuxrt_hwdet_has_feature(TUXRT_FEAT_PCLMUL)) {
        atomic_store_explicit(&crc32c_impl, crc32c_pclmul, memory_order_relaxed);
        crc32c_backend_name = "pclmul";
    } else
#endif
#if defined(ULTRACRC_HAVE_ARM64_PMULL)
    if (tuxrt_hwdet_has_feature(TUXRT_FEAT_PCLMUL)) {
        atomic_store_explicit(&crc32c_impl, crc32c_pmull, memory_order_relaxed);
        crc32c_backend_name = "pmull";
    } else
#endif
#if defined(ULTRACRC_HAVE_RISCV_ZBC)
    {
        atomic_store_explicit(&crc32c_impl, crc32c_zbc, memory_order_relaxed);
        crc32c_backend_name = "riscv_zbc";
    } else
#endif
    { /* fallback sw ya establecido */ }
}

static void ultracrc_ensure(void)
{
    (void)pthread_once(&ultracrc_once, ultracrc_global_init);
}

static inline crc16_impl_t crc16_dispatch(void)
{
    crc16_impl_t fn = atomic_load_explicit(&crc16_impl, memory_order_relaxed);
    if (__builtin_expect(fn == NULL, 0)) { ultracrc_ensure(); fn = atomic_load_explicit(&crc16_impl, memory_order_relaxed); }
    return fn;
}

static inline crc32_impl_t crc32_mpeg2_dispatch(void)
{
    crc32_impl_t fn = atomic_load_explicit(&crc32_mpeg2_impl, memory_order_relaxed);
    if (__builtin_expect(fn == NULL, 0)) { ultracrc_ensure(); fn = atomic_load_explicit(&crc32_mpeg2_impl, memory_order_relaxed); }
    return fn;
}

static inline crc64_impl_t crc64_ecma_dispatch(void)
{
    crc64_impl_t fn = atomic_load_explicit(&crc64_ecma_impl, memory_order_relaxed);
    if (__builtin_expect(fn == NULL, 0)) { ultracrc_ensure(); fn = atomic_load_explicit(&crc64_ecma_impl, memory_order_relaxed); }
    return fn;
}

static inline crc32_impl_t crc32e_dispatch(void)
{
    crc32_impl_t fn = atomic_load_explicit(&crc32e_impl, memory_order_relaxed);
    if (__builtin_expect(fn == NULL, 0)) { ultracrc_ensure(); fn = atomic_load_explicit(&crc32e_impl, memory_order_relaxed); }
    return fn;
}

static inline crc32_impl_t crc32c_dispatch(void)
{
    crc32_impl_t fn = atomic_load_explicit(&crc32c_impl, memory_order_relaxed);
    if (__builtin_expect(fn == NULL, 0)) { ultracrc_ensure(); fn = atomic_load_explicit(&crc32c_impl, memory_order_relaxed); }
    return fn;
}

/* =============================================================================
 * API interna (protocolo): CRC-16/32/64
 * ============================================================================= */

uint16_t ultracrc_crc_i(const uint8_t *buf, size_t len, uint16_t prev)
{
    if (buf == NULL || len == 0) return prev;
    return crc16_dispatch()(prev, buf, len);
}

uint32_t ultracrc_crc_ii(const uint8_t *buf, size_t len, uint32_t prev)
{
    if (buf == NULL || len == 0) return prev;
    return crc32_mpeg2_dispatch()(prev, buf, len);
}

uint64_t ultracrc_crc_iii(const uint8_t *buf, size_t len, uint64_t prev)
{
    if (buf == NULL || len == 0) return prev;
    return crc64_ecma_dispatch()(prev, buf, len);
}

/* CRC-32/Ethernet y CRC-32C exponen el VALOR FINAL estándar (con xorout), por lo
 * que las funciones de algoritmo interno (registro) se envuelven aquí. */
uint32_t ultracrc_crc_iv(const uint8_t *buf, size_t len, uint32_t prev)
{
    if (buf == NULL || len == 0) return prev;
    uint32_t reg = prev ^ CRC32E_XOROUT;
    reg = crc32e_dispatch()(reg, buf, len);
    return reg ^ CRC32E_XOROUT;
}

uint32_t ultracrc_crc_v(const uint8_t *buf, size_t len, uint32_t prev)
{
    uint32_t reg = prev ^ CRC32C_XOROUT;
    reg = crc32c_dispatch()(reg, buf, len);
    return reg ^ CRC32C_XOROUT;
}

uint64_t ultracrc_compute(tuxrc_crc_algo_e algo, const uint8_t *buf, size_t len, uint64_t prev)
{
    switch (algo) {
    case CRC_I:   return (uint64_t)ultracrc_crc_i(buf, len, (uint16_t)prev);
    case CRC_II:  return (uint64_t)ultracrc_crc_ii(buf, len, (uint32_t)prev);
    case CRC_III: return ultracrc_crc_iii(buf, len, prev);
    case CRC_IV:  return (uint64_t)ultracrc_crc_iv(buf, len, (uint32_t)prev);
    case CRC_V:   return (uint64_t)ultracrc_crc_v(buf, len, (uint32_t)prev);
    default:      return 0u;
    }
}

/* =============================================================================
 * API pública (ABI C): CRC-32C acelerado
 * ============================================================================= */

uint32_t tuxrt_ultracrc32(const void *data, size_t len)
{
    uint32_t crc = CRC32C_INIT;
    if (data != NULL && len > 0)
        crc = crc32c_dispatch()(crc, (const uint8_t*)data, len);
    return crc ^ CRC32C_XOROUT;
}

uint32_t ultracrc_crc32c_raw(const void *buf, size_t len, uint32_t prev)
{
    if (buf == NULL || len == 0) return prev;
    return crc32c_dispatch()(prev, (const uint8_t*)buf, len);
}

uint32_t ultracrc_crc32e_raw(const void *buf, size_t len, uint32_t prev)
{
    if (buf == NULL || len == 0) return prev;
    return crc32e_dispatch()(prev, (const uint8_t*)buf, len);
}

/* =============================================================================
 * Contexto de streaming (incremental)
 * ============================================================================= */

static uint64_t algo_init_value(tuxrc_crc_algo_e algo)
{
    switch (algo) {
    case CRC_I:   return ULTRACRC_INIT_I;
    case CRC_II:  return ULTRACRC_INIT_II;
    case CRC_III: return ULTRACRC_INIT_III;
    case CRC_IV:  return ULTRACRC_INIT_IV;
    case CRC_V:   return ULTRACRC_INIT_V;
    default:      return 0u;
    }
}

static uint64_t algo_xorout(tuxrc_crc_algo_e algo)
{
    switch (algo) {
    case CRC_IV:  return CRC32E_XOROUT;
    case CRC_V:   return CRC32C_XOROUT;
    default:      return 0u;   /* CRC_I/II/III tienen xorout = 0 */
    }
}

void ultracrc_ctx_init(tuxrc_crc_ctx_t *ctx, tuxrc_crc_algo_e algo)
{
    if (ctx == NULL) return;
    ctx->algo  = (uint8_t)algo;
    /* `state` almacena el REGISTRO crudo del CRC. El valor de arranque del
     * contrato (`prev`, valor final del mensaje vacío) se convierte a registro
     * deshaciendo el xorout: registro_inicial = arranque ^ xorout. */
    ctx->state = algo_init_value(algo) ^ algo_xorout(algo);
}

void ultracrc_ctx_update(tuxrc_crc_ctx_t *ctx, const uint8_t *buf, size_t len)
{
    if (ctx == NULL || buf == NULL || len == 0) return;
    switch ((tuxrc_crc_algo_e)ctx->algo) {
    case CRC_I:   ctx->state = crc16_dispatch()((uint16_t)ctx->state, buf, len); break;
    case CRC_II:  ctx->state = crc32_mpeg2_dispatch()((uint32_t)ctx->state, buf, len); break;
    case CRC_III: ctx->state = crc64_ecma_dispatch()(ctx->state, buf, len); break;
    case CRC_IV:  ctx->state = crc32e_dispatch()((uint32_t)ctx->state, buf, len); break;
    case CRC_V:   ctx->state = crc32c_dispatch()((uint32_t)ctx->state, buf, len); break;
    default: break;
    }
}

uint64_t ultracrc_ctx_final(const tuxrc_crc_ctx_t *ctx)
{
    if (ctx == NULL) return 0u;
    return ctx->state ^ algo_xorout((tuxrc_crc_algo_e)ctx->algo);
}

/* =============================================================================
 * API pública (ABI C): CRC-32/Ethernet + streaming incremental
 * =============================================================================
 * Los envoltorios copian los campos del contexto público (`tuxrt_crc_ctx_t`)
 * al contexto interno (`tuxrc_crc_ctx_t`) para evitar el aliasing estricto
 * entre tipos distintos. Ambas estructuras comparten idéntica disposición
 * (state u64 + algo u8 + relleno), por lo que el coste es una copia de 16 B
 * por llamada, despreciable frente al cálculo del CRC del bloque. */

uint32_t tuxrt_ultracrc32e(const void *data, size_t len)
{
    uint32_t crc = CRC32E_INIT;
    if (data != NULL && len > 0)
        crc = crc32e_dispatch()(crc, (const uint8_t*)data, len);
    return crc ^ CRC32E_XOROUT;
}

void tuxrt_ultracrc_ctx_init(tuxrt_crc_ctx_t *ctx, tuxrt_crc_algo_t algo)
{
    if (ctx == NULL) return;
    tuxrc_crc_ctx_t ic;
    ultracrc_ctx_init(&ic, (tuxrc_crc_algo_e)algo);
    ctx->state = ic.state;
    ctx->algo  = ic.algo;
    memset(ctx->reserved, 0, sizeof(ctx->reserved));
}

void tuxrt_ultracrc_ctx_update(tuxrt_crc_ctx_t *ctx, const void *data, size_t len)
{
    if (ctx == NULL) return;
    tuxrc_crc_ctx_t ic;
    ic.state = ctx->state;
    ic.algo  = ctx->algo;
    ultracrc_ctx_update(&ic, (const uint8_t*)data, len);
    ctx->state = ic.state;
}

uint64_t tuxrt_ultracrc_ctx_final(const tuxrt_crc_ctx_t *ctx)
{
    if (ctx == NULL) return 0u;
    tuxrc_crc_ctx_t ic;
    ic.state = ctx->state;
    ic.algo  = ctx->algo;
    return ultracrc_ctx_final(&ic);
}

/* =============================================================================
 * Consulta de backend activo (diagnóstico)
 * ============================================================================= */

const char *ultracrc_backend_name_get(void)   { ultracrc_ensure(); return crc32c_backend_name; }
const char *ultracrc_backend_name_crc16(void) { ultracrc_ensure(); return crc16_backend_name; }
const char *ultracrc_backend_name_crc32(void) { ultracrc_ensure(); return crc32_mpeg2_backend_name; }
const char *ultracrc_backend_name_crc64(void) { ultracrc_ensure(); return crc64_ecma_backend_name; }
const char *ultracrc_backend_name_crc32e(void){ ultracrc_ensure(); return crc32e_backend_name; }
const char *ultracrc_backend_name_crc32c(void){ ultracrc_ensure(); return crc32c_backend_name; }
