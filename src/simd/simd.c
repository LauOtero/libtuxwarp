/*
 * simd.c — Capa SIMD portable con dispatch EN TIEMPO DE EJECUCIÓN.
 *
 * Implementa el modelo descrito en simd.h y en docs/ACELERACION_HARDWARE_HAL.md:
 *   1. Binario base con la ISA base de la arquitectura (SSE2 / NEON / escalar).
 *   2. Cada kernel acelerado aislado con __attribute__((target(...))).
 *   3. Sondeo en tiempo de ejecución + verificación bit-exacta + selección del
 *      backend más rápido; publicación UNA sola vez en simd_init().
 *
 * Determinismo: tras simd_init() la tabla de punteros queda CONGELADA; el
 * camino caliente es una carga atómica acquire + salto indirecto, sin bloqueos
 * ni asignación dinámica. WCET del camino caliente = O(n/16) iteraciones de
 * store/load con cota estática demostrable (sin ramas impredecibles fuera del
 * bucle de cola, que acota a 15 píxeles finales).
 */
#include "simd.h"

#include <string.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <pthread.h>
#include <time.h>

#define SIMD_ALIGNED(n) __attribute__((aligned(n)))

/* ------------------------------------------------------------------ */
/* Detección de arquitectura en COMPILACIÓN                            */
/* ------------------------------------------------------------------ */

#if defined(__x86_64__) || defined(_M_X64)
    #include <immintrin.h>
    #include <cpuid.h>
    #define SIMD_X86   1
    #define SIMD_ARM64 0
#elif defined(__aarch64__)
    #include <arm_neon.h>
    #define SIMD_X86   0
    #define SIMD_ARM64 1
#else
    #define SIMD_X86   0
    #define SIMD_ARM64 0
#endif

/* La capa de dispatch runtime sólo se activa si CMake habilitó USE_SIMD
 * (define SIMD_ENABLED). Con SIMD_ENABLED=0 se usa siempre el backend
 * "portable" (las rutinas de libc), preservando portabilidad absoluta. */
#if defined(SIMD_ENABLED) && SIMD_ENABLED
    #define SIMD_RT 1
#else
    #define SIMD_RT 0
#endif

/* ------------------------------------------------------------------ */
/* Estado de dispatch (congelado en simd_init)                         */
/* ------------------------------------------------------------------ */

typedef void     (*simd_zero_fn)(void* dst, size_t n);
typedef void     (*simd_copy_fn)(void* dst, const void* src, size_t n);
typedef uint32_t (*simd_hash_fn)(const void* data, size_t n);

static SIMD_ALIGNED(64) _Atomic(simd_zero_fn) s_zero_fn;
static SIMD_ALIGNED(64) _Atomic(simd_copy_fn) s_copy_fn;
static SIMD_ALIGNED(64) _Atomic(simd_hash_fn) s_hash_fn;
static _Atomic(const char*) s_name;

static pthread_once_t s_once = PTHREAD_ONCE_INIT;

static void simd_init_all(void);
static void simd_init_slow(void) { (void)pthread_once(&s_once, simd_init_all); }

static inline void simd_ensure_init(void) {
    if (__builtin_expect(atomic_load_explicit(&s_zero_fn, memory_order_acquire) == NULL, 0)) {
        simd_init_slow();
    }
}

/* ------------------------------------------------------------------ */
/* Kernels PORTABLE (referencia universal = rutinas de libc)           */
/* ------------------------------------------------------------------ */

static void simd_zero_portable(void* dst, size_t n) {
    memset(dst, 0, n);
}

static void simd_copy_portable(void* dst, const void* src, size_t n) {
    memcpy(dst, src, n);
}

/* ------------------------------------------------------------------ */
/* Kernels x86-64                                                      */
/* ------------------------------------------------------------------ */

#if SIMD_X86
/* --- SSE2 (línea base de x86-64, siempre disponible) --- */
static void simd_zero_sse2(void* dst, size_t n) {
    uint8_t* p = (uint8_t*)dst;
    size_t i = 0;
    const __m128i z = _mm_setzero_si128();
    for (; i + 16u <= n; i += 16u) _mm_storeu_si128((__m128i*)(p + i), z);
    for (; i < n; i++) p[i] = 0u;
}

static void simd_copy_sse2(void* dst, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    size_t i = 0;
    for (; i + 16u <= n; i += 16u) {
        _mm_storeu_si128((__m128i*)(d + i), _mm_loadu_si128((const __m128i*)(s + i)));
    }
    for (; i < n; i++) d[i] = s[i];
}

/* --- AVX2 (32 B/iter) --- */
__attribute__((target("avx2")))
static void simd_zero_avx2(void* dst, size_t n) {
    uint8_t* p = (uint8_t*)dst;
    size_t i = 0;
    const __m256i z = _mm256_setzero_si256();
    const __m128i z128 = _mm_setzero_si128();
    for (; i + 32u <= n; i += 32u) _mm256_storeu_si256((__m256i*)(p + i), z);
    for (; i + 16u <= n; i += 16u) _mm_storeu_si128((__m128i*)(p + i), z128);
    for (; i < n; i++) p[i] = 0u;
}

__attribute__((target("avx2")))
static void simd_copy_avx2(void* dst, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    size_t i = 0;
    for (; i + 32u <= n; i += 32u) {
        _mm256_storeu_si256((__m256i*)(d + i), _mm256_loadu_si256((const __m256i*)(s + i)));
    }
    for (; i + 16u <= n; i += 16u) {
        _mm_storeu_si128((__m128i*)(d + i), _mm_loadu_si128((const __m128i*)(s + i)));
    }
    for (; i < n; i++) d[i] = s[i];
}

/* --- AVX-512F (64 B/iter; AVX2 implicado para el tramo de 32 B) --- */
__attribute__((target("avx512f,avx2")))
static void simd_zero_avx512(void* dst, size_t n) {
    uint8_t* p = (uint8_t*)dst;
    size_t i = 0;
    const __m512i z = _mm512_setzero_si512();
    const __m256i z256 = _mm256_setzero_si256();
    const __m128i z128 = _mm_setzero_si128();
    for (; i + 64u <= n; i += 64u) _mm512_storeu_si512((void*)(p + i), z);
    for (; i + 32u <= n; i += 32u) _mm256_storeu_si256((__m256i*)(p + i), z256);
    for (; i + 16u <= n; i += 16u) _mm_storeu_si128((__m128i*)(p + i), z128);
    for (; i < n; i++) p[i] = 0u;
}

__attribute__((target("avx512f,avx2")))
static void simd_copy_avx512(void* dst, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    size_t i = 0;
    for (; i + 64u <= n; i += 64u) {
        _mm512_storeu_si512((void*)(d + i), _mm512_loadu_si512((const void*)(s + i)));
    }
    for (; i + 32u <= n; i += 32u) {
        _mm256_storeu_si256((__m256i*)(d + i), _mm256_loadu_si256((const __m256i*)(s + i)));
    }
    for (; i + 16u <= n; i += 16u) {
        _mm_storeu_si128((__m128i*)(d + i), _mm_loadu_si128((const __m128i*)(s + i)));
    }
    for (; i < n; i++) d[i] = s[i];
}

/* --- Hash AVX2 (8 lanes de 32 bits) --- */
__attribute__((target("avx2")))
static uint32_t simd_hash_avx2(const void* data, size_t size) {
    const uint32_t* ptr = (const uint32_t*)data;
    __m256i hash_state = _mm256_set1_epi32(0x45d9f3b);

    while (size >= 32) {
        __m256i data_vec = _mm256_loadu_si256((const __m256i*)ptr);
        /* Mezcla de 32 bits en las OCHO lanes.
         * `_mm256_mul_epu32` (VPMULUDQ) solo multiplica las lanes pares y
         * descarta las impares: con ella 3/4 del buffer no influían en el
         * hash y el CRC de WAL/golden image no detectaba la corrupción. */
        hash_state = _mm256_mullo_epi32(hash_state, data_vec);
        hash_state = _mm256_xor_si256(hash_state, _mm256_srli_epi32(hash_state, 15));
        /* Reinyecta los datos: evita que una lane se colapse a 0. */
        hash_state = _mm256_add_epi32(hash_state, data_vec);
        ptr += 8;
        size -= 32;
    }

    uint32_t result[8];
    _mm256_storeu_si256((__m256i*)result, hash_state);

    /* Pliega TODAS las lanes (antes solo result[0] y result[4]). */
    uint32_t hash = result[0] ^ result[1] ^ result[2] ^ result[3] ^
                    result[4] ^ result[5] ^ result[6] ^ result[7];
    while (size >= 4) {
        hash ^= ptr[0];
        hash = (hash << 5) | (hash >> 27);
        hash = hash * 0x45d9f3b;
        ptr++;
        size -= 4;
    }

    return hash;
}
#endif /* SIMD_X86 */

/* ------------------------------------------------------------------ */
/* Kernels AArch64 (NEON es obligatorio en ARMv8-A: línea base)       */
/* ------------------------------------------------------------------ */

#if SIMD_ARM64
static void simd_zero_neon(void* dst, size_t n) {
    uint8_t* p = (uint8_t*)dst;
    size_t i = 0;
    const uint64x2_t z = vdupq_n_u64(0);
    for (; i + 32u <= n; i += 32u) {
        vst1q_u64((uint64_t*)(p + i), z);
        vst1q_u64((uint64_t*)(p + i + 16u), z);
    }
    for (; i + 16u <= n; i += 16u) vst1q_u64((uint64_t*)(p + i), z);
    for (; i < n; i++) p[i] = 0u;
}

static void simd_copy_neon(void* dst, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    size_t i = 0;
    for (; i + 32u <= n; i += 32u) {
        vst1q_u64((uint64_t*)(d + i),       vld1q_u64((const uint64_t*)(s + i)));
        vst1q_u64((uint64_t*)(d + i + 16u), vld1q_u64((const uint64_t*)(s + i + 16u)));
    }
    for (; i + 16u <= n; i += 16u) {
        vst1q_u64((uint64_t*)(d + i), vld1q_u64((const uint64_t*)(s + i)));
    }
    for (; i < n; i++) d[i] = s[i];
}

static uint32_t simd_hash_neon(const void* data, size_t size) {
    const uint32_t* ptr = (const uint32_t*)data;
    uint32x4_t hash_state = vdupq_n_u32(0x45d9f3b);

    while (size >= 16) {
        uint32x4_t data_vec = vld1q_u32(ptr);
        hash_state = vmulq_u32(hash_state, data_vec);
        hash_state = veorq_u32(hash_state, vshrq_n_u32(hash_state, 15));
        /* Reinyecta los datos: evita que una lane se colapse a 0. */
        hash_state = vaddq_u32(hash_state, data_vec);
        ptr += 4;
        size -= 16;
    }

    uint32_t result[4];
    vst1q_u32(result, hash_state);

    uint32_t hash = result[0] ^ result[1] ^ result[2] ^ result[3];
    while (size >= 4) {
        hash ^= ptr[0];
        hash = (hash << 5) | (hash >> 27);
        hash = hash * 0x45d9f3b;
        ptr++;
        size -= 4;
    }

    return hash;
}
#endif /* SIMD_ARM64 */

/* ------------------------------------------------------------------ */
/* Registro de backends, verificación y selección                      */
/* ------------------------------------------------------------------ */

typedef struct { const char* name; simd_zero_fn fn; bool ok; } simd_zero_entry_t;
typedef struct { const char* name; simd_copy_fn fn; bool ok; } simd_copy_entry_t;

static simd_zero_entry_t s_zero_backends[] = {
    { "portable", simd_zero_portable, true },
#if SIMD_RT && SIMD_X86
    { "sse2",     simd_zero_sse2,     false },
    { "avx2",     simd_zero_avx2,     false },
    { "avx512",   simd_zero_avx512,   false },
#endif
#if SIMD_RT && SIMD_ARM64
    { "neon",     simd_zero_neon,     false },
#endif
};

static simd_copy_entry_t s_copy_backends[] = {
    { "portable", simd_copy_portable, true },
#if SIMD_RT && SIMD_X86
    { "sse2",     simd_copy_sse2,     false },
    { "avx2",     simd_copy_avx2,     false },
    { "avx512",   simd_copy_avx512,   false },
#endif
#if SIMD_RT && SIMD_ARM64
    { "neon",     simd_copy_neon,     false },
#endif
};

/* --- Verificación bit-exacta contra la referencia portable --- *
 * Comprueba (a) que el resultado copiado/zerado coincide y (b) que NO se
 * escribe fuera de [0,len): un kernel que desborda el destino es un fallo de
 * seguridad y se descarta aunque acierte el valor. */
static SIMD_ALIGNED(64) uint8_t s_vref[520];
static SIMD_ALIGNED(64) uint8_t s_vdst[520];
static const uint8_t s_vfill = 0x5Au;

static bool simd_verify_zero(simd_zero_fn fn) {
    static const size_t lens[] = {
        0u,1u,3u,7u,8u,15u,16u,17u,31u,32u,33u,63u,64u,65u,
        127u,128u,129u,255u,256u,257u,511u,512u
    };
    for (size_t k = 0; k < sizeof(lens)/sizeof(lens[0]); k++) {
        const size_t n = lens[k];
        memset(s_vdst, s_vfill, sizeof(s_vdst));
        fn(s_vdst, n);
        for (size_t i = 0; i < n; i++) if (s_vdst[i] != 0u) return false;
        for (size_t i = n; i < sizeof(s_vdst); i++) if (s_vdst[i] != s_vfill) return false;
    }
    return true;
}

static bool simd_verify_copy(simd_copy_fn fn) {
    static const size_t lens[] = {
        0u,1u,3u,7u,8u,15u,16u,17u,31u,32u,33u,63u,64u,65u,
        127u,128u,129u,255u,256u,257u,511u,512u
    };
    for (size_t i = 0; i < sizeof(s_vref); i++) s_vref[i] = (uint8_t)(i * 31u + 7u);
    for (size_t k = 0; k < sizeof(lens)/sizeof(lens[0]); k++) {
        const size_t n = lens[k];
        memset(s_vdst, s_vfill, sizeof(s_vdst));
        fn(s_vdst, s_vref, n);
        if (memcmp(s_vdst, s_vref, n) != 0) return false;
        for (size_t i = n; i < sizeof(s_vdst); i++) if (s_vdst[i] != s_vfill) return false;
    }
    return true;
}

static void simd_verify_zero_candidate(const char* name, simd_zero_fn fn) {
    const size_t n = sizeof(s_zero_backends)/sizeof(s_zero_backends[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(s_zero_backends[i].name, name) == 0) {
            s_zero_backends[i].ok = simd_verify_zero(fn);
            return;
        }
    }
}

static void simd_verify_copy_candidate(const char* name, simd_copy_fn fn) {
    const size_t n = sizeof(s_copy_backends)/sizeof(s_copy_backends[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(s_copy_backends[i].name, name) == 0) {
            s_copy_backends[i].ok = simd_verify_copy(fn);
            return;
        }
    }
}

/* --- Medición (fase única de init). No altera el resultado: todas las rutas
 * verificadas son bit-exactas; sólo elige la más barata en ESTA CPU. --- */
#define SIMD_SEL_LEN    4096u
#define SIMD_SEL_ROUNDS 3u
#define SIMD_SEL_ITERS  256u

static SIMD_ALIGNED(64) uint8_t s_bench_dst[SIMD_SEL_LEN];
static SIMD_ALIGNED(64) uint8_t s_bench_src[SIMD_SEL_LEN];

static uint64_t simd_bench_start(void) {
    struct timespec t0;
    (void)clock_gettime(CLOCK_MONOTONIC, &t0);
    return (uint64_t)t0.tv_sec * 1000000000ull + (uint64_t)t0.tv_nsec;
}

static uint64_t simd_bench_zero(simd_zero_fn fn) {
    for (uint32_t i = 0; i < SIMD_SEL_ITERS; i++) fn(s_bench_dst, sizeof(s_bench_dst));
    uint64_t best = UINT64_MAX;
    for (uint32_t r = 0; r < SIMD_SEL_ROUNDS; r++) {
        const uint64_t t0 = simd_bench_start();
        for (uint32_t i = 0; i < SIMD_SEL_ITERS; i++) fn(s_bench_dst, sizeof(s_bench_dst));
        const uint64_t dt = simd_bench_start() - t0;
        if (dt < best) best = dt;
    }
    return best;
}

static uint64_t simd_bench_copy(simd_copy_fn fn) {
    for (uint32_t i = 0; i < SIMD_SEL_ITERS; i++) fn(s_bench_dst, s_bench_src, sizeof(s_bench_dst));
    uint64_t best = UINT64_MAX;
    for (uint32_t r = 0; r < SIMD_SEL_ROUNDS; r++) {
        const uint64_t t0 = simd_bench_start();
        for (uint32_t i = 0; i < SIMD_SEL_ITERS; i++) fn(s_bench_dst, s_bench_src, sizeof(s_bench_dst));
        const uint64_t dt = simd_bench_start() - t0;
        if (dt < best) best = dt;
    }
    return best;
}

/* --- Fast path variables: congelados después de simd_init(). --- */
static simd_zero_fn s_zero_fast_path;   /* escrito una sola vez en simd_init() */
static simd_copy_fn s_copy_fast_path;   /* escrito una sola vez en simd_init() */

/* Establece los fast paths después de congelar la selección. */
static void simd_set_fast_path(simd_zero_fn zero_fn, simd_copy_fn copy_fn) {
    s_zero_fast_path = zero_fn;
    s_copy_fast_path = copy_fn;
}

static inline simd_zero_fn simd_zero_fast_path_get(void) {
    return s_zero_fast_path;
}

static inline simd_copy_fn simd_copy_fast_path_get(void) {
    return s_copy_fast_path;
}

/* --- Cache de fast paths para la ruta crítica (llenado por init). --- */
simd_zero_fn simd_zero_cached_fn = NULL;
simd_copy_fn simd_copy_cached_fn = NULL;

static inline void simd_cache_fast_paths(void) {
    if (__builtin_expect(simd_zero_cached_fn == NULL, 0)) {
        simd_zero_cached_fn = simd_zero_fast_path_get();
        simd_copy_cached_fn = simd_copy_fast_path_get();
        if (__builtin_expect(simd_zero_cached_fn == NULL, 0)) {
            simd_ensure_init();
            simd_zero_cached_fn = simd_zero_fast_path_get();
            simd_copy_cached_fn = simd_copy_fast_path_get();
        }
    }
}

/* --- Sondeo de CPU en tiempo de ejecución --- */

#if SIMD_RT && SIMD_X86
static simd_zero_fn simd_select_zero_inner(void) {
    const size_t n = sizeof(s_zero_backends)/sizeof(s_zero_backends[0]);
    simd_zero_fn best_fn = simd_zero_portable;
    uint64_t     best_cost = UINT64_MAX;
    for (size_t i = 0; i < n; i++) {
        if (!s_zero_backends[i].ok) continue;
        const uint64_t c = simd_bench_zero(s_zero_backends[i].fn);
        if (c < best_cost) { best_cost = c; best_fn = s_zero_backends[i].fn; }
    }
    atomic_store_explicit(&s_zero_fn, best_fn, memory_order_release);
    return best_fn;
}
#endif /* SIMD_RT && SIMD_X86 */

/* --- Selecciona el fast path de cero en tiempo de ejecución --- */

#if SIMD_RT && SIMD_X86
static const char* simd_select_zero(void) {
    simd_select_zero_inner();
    return "x86-dispatched";
}
#else
static const char* simd_select_zero(void) {
    return "portable";
}
#endif /* SIMD_RT && SIMD_X86 */

static const char* simd_select_copy(void) {
    const size_t n = sizeof(s_copy_backends)/sizeof(s_copy_backends[0]);
    simd_copy_fn best_fn = simd_copy_portable;
    const char*  best_name = "portable";
    uint64_t     best_cost = UINT64_MAX;
    for (size_t i = 0; i < n; i++) {
        if (!s_copy_backends[i].ok) continue;
        const uint64_t c = simd_bench_copy(s_copy_backends[i].fn);
        if (c < best_cost) { best_cost = c; best_fn = s_copy_backends[i].fn; best_name = s_copy_backends[i].name; }
    }
    atomic_store_explicit(&s_copy_fn, best_fn, memory_order_release);
    return best_name;
}

/* --- Sondeo de CPU en tiempo de ejecución --- */

#if SIMD_RT && SIMD_X86
static uint64_t simd_xgetbv0(void) {
    unsigned lo = 0u, hi = 0u;
    __asm__ __volatile__(".byte 0x0f, 0x01, 0xd0" : "=a"(lo), "=d"(hi) : "c"(0u));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

/* Devuelve 0 = sólo línea base (SSE2), 2 = AVX2, 5 = AVX-512F.
 * Requiere OSXSAVE + XGETBV válidos: sin soporte del SO de guardar YMM/ZMM el
 * uso de esas instrucciones provocaría #UD (SIGILL). */
static int simd_x86_level(void) {
    unsigned eax, ebx, ecx, edx;
    if (__get_cpuid_max(0, NULL) < 7u) return 0;
    __cpuid(1, eax, ebx, ecx, edx);
    const bool osxsave = ((ecx >> 27) & 1u) != 0u;
    const bool avx_cpu = ((ecx >> 28) & 1u) != 0u;
    const uint64_t xcr0 = osxsave ? simd_xgetbv0() : 0u;
    const bool ymm = osxsave && ((xcr0 & 0x06u) == 0x06u);
    const bool zmm = osxsave && ((xcr0 & 0xE6u) == 0xE6u);
    if (!(avx_cpu && ymm)) return 0;
    __cpuid_count(7, 0, eax, ebx, ecx, edx);
    const bool avx2    = ((ebx >>  5) & 1u) != 0u;
    const bool avx512f = ((ebx >> 16) & 1u) != 0u && zmm;
    if (avx512f) return 5;
    if (avx2)    return 2;
    return 0;
}
#endif /* SIMD_RT && SIMD_X86 */

static void simd_init_all(void) {
    /* ---- Fase 1: estado mínimo correcto (portable), publicable de inmediato.
     * Un lector concurrente ve la referencia lenta pero exacta, nunca se
     * bloquea. */
    atomic_store_explicit(&s_zero_fn, simd_zero_portable, memory_order_relaxed);
    atomic_store_explicit(&s_copy_fn, simd_copy_portable, memory_order_relaxed);
    atomic_store_explicit(&s_hash_fn, simd_hash_fallback, memory_order_relaxed);
    atomic_store_explicit(&s_name, "portable", memory_order_release);

    /* ---- Fase 2: candidatos por ISA + verificación + selección ---- */
#if SIMD_RT && SIMD_X86
    simd_verify_zero_candidate("sse2", simd_zero_sse2);
    simd_verify_copy_candidate("sse2", simd_copy_sse2);
    const int lvl = simd_x86_level();
    if (lvl >= 2) {
        simd_verify_zero_candidate("avx2", simd_zero_avx2);
        simd_verify_copy_candidate("avx2", simd_copy_avx2);
        atomic_store_explicit(&s_hash_fn, simd_hash_avx2, memory_order_release);
    }
    if (lvl >= 5) {
        simd_verify_zero_candidate("avx512", simd_zero_avx512);
        simd_verify_copy_candidate("avx512", simd_copy_avx512);
    }
#endif
#if SIMD_RT && SIMD_ARM64
    simd_verify_zero_candidate("neon", simd_zero_neon);
    simd_verify_copy_candidate("neon", simd_copy_neon);
    atomic_store_explicit(&s_hash_fn, simd_hash_neon, memory_order_release);
#endif

    simd_select_zero();
    const char* name = simd_select_copy();
    atomic_store_explicit(&s_name, name, memory_order_release);
}

/* ------------------------------------------------------------------ */
/* API pública                                                        */
/* ------------------------------------------------------------------ */

API void simd_init(void) {
    simd_ensure_init();
}

API const char* simd_backend_name(void) {
    simd_ensure_init();
    return atomic_load_explicit(&s_name, memory_order_acquire);
}

API uint32_t simd_selftest(void) {
    simd_ensure_init();
    uint32_t failures = 0u;

    const simd_zero_fn zfn = atomic_load_explicit(&s_zero_fn, memory_order_relaxed);
    if (zfn != NULL && zfn != simd_zero_portable && !simd_verify_zero(zfn)) {
        failures++;
        /* Degradación a la referencia portable (nunca se devuelven datos
         * incorrectos). */
        atomic_store_explicit(&s_zero_fn, simd_zero_portable, memory_order_release);
    }

    const simd_copy_fn cfn = atomic_load_explicit(&s_copy_fn, memory_order_relaxed);
    if (cfn != NULL && cfn != simd_copy_portable && !simd_verify_copy(cfn)) {
        failures++;
        atomic_store_explicit(&s_copy_fn, simd_copy_portable, memory_order_release);
    }
    if (failures > 0u) atomic_store_explicit(&s_name, "portable", memory_order_release);
    return failures;
}

API void simd_batch_zero(void* ptr, size_t count) {
    if (count == 0u) return;
    simd_zero_fn fn = atomic_load_explicit(&s_zero_fn, memory_order_acquire);
    if (__builtin_expect(fn == NULL, 0)) {
        simd_init_slow();
        fn = atomic_load_explicit(&s_zero_fn, memory_order_acquire);
    }
    fn(ptr, count);
}

API void simd_batch_copy(void* dst, const void* src, size_t count) {
    if (count == 0u) return;
    simd_copy_fn fn = atomic_load_explicit(&s_copy_fn, memory_order_acquire);
    if (__builtin_expect(fn == NULL, 0)) {
        simd_init_slow();
        fn = atomic_load_explicit(&s_copy_fn, memory_order_acquire);
    }
    fn(dst, src, count);
}

API void simd_memcpy(void* __restrict__ dst, const void* __restrict__ src, size_t size) {
    if (size == 0u) return;
    simd_copy_fn fn = atomic_load_explicit(&s_copy_fn, memory_order_acquire);
    if (__builtin_expect(fn == NULL, 0)) {
        simd_init_slow();
        fn = atomic_load_explicit(&s_copy_fn, memory_order_acquire);
    }
    fn(dst, src, size);
}

API uint32_t simd_hash(const void* data, size_t size) {
    simd_hash_fn fn = atomic_load_explicit(&s_hash_fn, memory_order_acquire);
    if (__builtin_expect(fn == NULL, 0)) {
        simd_init_slow();
        fn = atomic_load_explicit(&s_hash_fn, memory_order_acquire);
    }
    return fn(data, size);
}
