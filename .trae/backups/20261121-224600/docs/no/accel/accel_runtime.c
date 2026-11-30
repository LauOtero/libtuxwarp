#include "accel/accel_runtime.h"
#include "hwdet.h"
#include <string.h>
#include <stdint.h>

static tuxrt_accel_ops_t ops = {0};
static int initialized = 0;

/* ============================ Escalar (fallback) ========================== */

static int find_command_scalar(const char* data, size_t len, char cmd) {
    const char* p = memchr(data, cmd, len);
    return p ? (int)(p - data) : -1;
}

static size_t skip_whitespace_scalar(const char* data, size_t len) {
    size_t i = 0;
    while (i < len && (data[i] == ' ' || data[i] == '\t' || data[i] == '\n' || data[i] == '\r')) i++;
    return i;
}

static size_t find_eol_scalar(const char* data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char c = data[i];
        if (c == '\n' || c == '\r') return i;
    }
    return len;
}

/* ================================ x86-64 AVX2 =============================
 *
 * Las rutas SIMD se compilan con `__attribute__((target("avx2")))` y se
 * seleccionan SOLO tras comprobar `tuxrt_hwdet_has_feature(TUXRT_FEAT_AVX2)`,
 * de modo que el binario no emite instrucciones AVX2 fuera de esos puntos y
 * nunca provoca SIGILL en CPUs sin AVX2.
 * ========================================================================= */

#if defined(__x86_64__)
#  include <immintrin.h>

__attribute__((target("avx2")))
static int find_command_avx2(const char* data, size_t len, char cmd) {
    const __m256i needle = _mm256_set1_epi8(cmd);
    size_t i = 0;
    for (; i + 32 <= len; i += 32) {
        __m256i chunk = _mm256_loadu_si256((const __m256i*)(const void*)(data + i));
        unsigned mask = (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(chunk, needle));
        if (mask != 0u) return (int)(i + (size_t)__builtin_ctz(mask));
    }
    for (; i < len; i++) {
        if (data[i] == cmd) return (int)i;
    }
    return -1;
}

__attribute__((target("avx2")))
static size_t skip_whitespace_avx2(const char* data, size_t len) {
    const __m256i vsp  = _mm256_set1_epi8(' ');
    const __m256i vtab = _mm256_set1_epi8('\t');
    const __m256i vnl  = _mm256_set1_epi8('\n');
    const __m256i vcr  = _mm256_set1_epi8('\r');
    size_t i = 0;
    for (; i + 32 <= len; i += 32) {
        __m256i chunk = _mm256_loadu_si256((const __m256i*)(const void*)(data + i));
        __m256i m = _mm256_or_si256(
            _mm256_or_si256(_mm256_cmpeq_epi8(chunk, vsp), _mm256_cmpeq_epi8(chunk, vtab)),
            _mm256_or_si256(_mm256_cmpeq_epi8(chunk, vnl), _mm256_cmpeq_epi8(chunk, vcr)));
        unsigned nonws = ~(unsigned)_mm256_movemask_epi8(m);
        if (nonws != 0u) return i + (size_t)__builtin_ctz(nonws);
    }
    while (i < len && (data[i] == ' ' || data[i] == '\t' || data[i] == '\n' || data[i] == '\r')) i++;
    return i;
}

__attribute__((target("avx2")))
static size_t find_eol_avx2(const char* data, size_t len) {
    const __m256i vnl = _mm256_set1_epi8('\n');
    const __m256i vcr = _mm256_set1_epi8('\r');
    size_t i = 0;
    for (; i + 32 <= len; i += 32) {
        __m256i chunk = _mm256_loadu_si256((const __m256i*)(const void*)(data + i));
        __m256i m = _mm256_or_si256(_mm256_cmpeq_epi8(chunk, vnl),
                                    _mm256_cmpeq_epi8(chunk, vcr));
        unsigned mask = (unsigned)_mm256_movemask_epi8(m);
        if (mask != 0u) return i + (size_t)__builtin_ctz(mask);
    }
    for (; i < len; i++) {
        char c = data[i];
        if (c == '\n' || c == '\r') return i;
    }
    return len;
}
#endif /* __x86_64__ */

/* =============================== ARM64 NEON ==============================
 *
 * En aarch64 NEON es baseline (siempre presente), pero se selecciona por
 * `tuxrt_hwdet_has_feature(TUXRT_FEAT_NEON)` para mantener el mismo contrato de
 * dispatch que x86-64. Procesa 16 bytes/ciclo (q-register) y localiza el primer
 * CR/LF con recuento de bits de la máscara de comparación.
 * ======================================================================== */

#if defined(__aarch64__)
#  include <arm_neon.h>

static size_t find_eol_neon(const char* data, size_t len) {
    const uint8x16_t vnl = vdupq_n_u8((uint8_t)'\n');
    const uint8x16_t vcr = vdupq_n_u8((uint8_t)'\r');
    size_t i = 0;
    for (; i + 16u <= len; i += 16u) {
        uint8x16_t chunk = vld1q_u8((const uint8_t*)(const void*)(data + i));
        uint8x16_t m = vorrq_u8(vceqq_u8(chunk, vnl), vceqq_u8(chunk, vcr));
        /* Cada coincidencia es 0xFF: la máscara son 16 bytes -> dos lanes u64. */
        uint64_t lo = vgetq_lane_u64(vreinterpretq_u64_u8(m), 0);
        uint64_t hi = vgetq_lane_u64(vreinterpretq_u64_u8(m), 1);
        if (lo != 0u) return i + (size_t)(__builtin_ctzll(lo) >> 3);
        if (hi != 0u) return i + 8u + (size_t)(__builtin_ctzll(hi) >> 3);
    }
    for (; i < len; i++) {
        char c = data[i];
        if (c == '\n' || c == '\r') return i;
    }
    return len;
}
#endif /* __aarch64__ */

/* ================================= Dispatch =============================== */

void tuxrt_accel_runtime_init(void) {
    if (initialized) return;
    tuxrt_hwdet_init();

    ops.find_command = find_command_scalar;
    ops.skip_whitespace = skip_whitespace_scalar;
    ops.find_eol = find_eol_scalar;

#if defined(__x86_64__)
    if (tuxrt_hwdet_has_feature(TUXRT_FEAT_AVX2)) {
        ops.find_command = find_command_avx2;
        ops.skip_whitespace = skip_whitespace_avx2;
        ops.find_eol = find_eol_avx2;
    }
#endif

#if defined(__aarch64__)
    if (tuxrt_hwdet_has_feature(TUXRT_FEAT_NEON)) {
        ops.find_eol = find_eol_neon;
    }
#endif

    initialized = 1;
}

const tuxrt_accel_ops_t* tuxrt_accel_runtime_get(void) {
    tuxrt_accel_runtime_init();
    return &ops;
}
