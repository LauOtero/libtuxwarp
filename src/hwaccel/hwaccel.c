/*
 * hwaccel.c — HAL de aceleración por hardware (CRC-32/IEEE + CRC-32C heredado
 *             + FEC Reed-Solomon).
 *
 * CONTRATOS DE EJECUCIÓN
 *   · Camino caliente: 0 asignaciones, 0 locks, 0 syscalls, 0 recursión.
 *     Despacho = 1 carga atómica acquire + rama predicha + salto indirecto.
 *   · Todos los bucles acotados por `len` o por constantes de compilación.
 *   · Pila acotada estáticamente (ver RS_MAX_D / TUXWARP_RS_TILE).
 *   · Inicialización: única fase bloqueante. Publicada con release; lectores
 *     nunca ven estado parcial. Bajo -DTUXWARP_HWACCEL_MINIMAL=1 no se hace
 *     NINGUNA lectura de sysfs/proc: init sólo cpuid/getauxval.
 *   · Toda ruta acelerada se verifica contra la referencia EN ESTA CPU antes
 *     de activarse. Si falla, se descarta permanentemente (blacklist). La
 *     referencia software siempre está disponible.
 *   · tx_timestamp_ns()       NO toca la red (puro CLOCK_MONOTONIC).
 *   · tx_hw_timestamp_ns()    Sólo syscalls no bloqueantes; sin PHC devuelve
 *                             ERROR_NOTSUP en µs. NUNCA se cuelga.
 *
 * ARQUITECTURAS
 *   CRC-32/IEEE (PDU EtherTux):
 *   x86-64   : PCLMULQDQ 4v×128 (plegado), AVX-512+VPCLMULQDQ (512 b),
 *              AVX2 slice-by-16 SW. NO hay instrucción escalar IEEE.
 *   AArch64  : instr. CRC IEEE ARMv8-A crc32b/h/w/x, PMULL (plegado), NEON.
 *   ARMv7    : NEON slice-by-16, GF NEON vtbl2 (Cortex-A7, BPI M2 Zero).
 *   Otras LE : slice-by-16 / slice-by-8 (referencia).
 *   CRC-32C (heredado):
 *   x86-64   : SSE4.2 x4 (HW), PCLMULQDQ, AVX-512+VPCLMULQDQ, AVX2 slice-by-16,
 *              GF AVX-512BW / AVX2 PSHUFB.
 *   AArch64  : ARMv8 CRC32C x4 (HW), NEON slice-by-16, GF NEON TBL.
 *
 * REQUISITOS: C11, little-endian, pthreads. Linux para sondeo de interfaces.
 *
 * CHANGELOG DE CORRECCIONES
 *   · crc_pclmul_impl: nuevo backend de plegado carry-less PCLMULQDQ (4 vías
 *     × 128 b) con las constantes reflejadas k16/k64 del CRC-32C de
 *     referencia (ultracrc.c). Bit-exacto con crc_ref_raw() y verificado en
 *     arranque antes de activarse. Rendimiento superior a la instrucción CRC32
 *     en CPUs donde una única secuencia crc32 queda ligada por latencia.
 *   · crc_vpclmul_impl: la versión anterior aplicaba clmul sobre el polinomio
 *     sin esquema de plegado y quedaba tras una guarda no satisfecha; se
 *     sustituye por el plegado VPCLMULQDQ de 512 b (portado de ultracrc.c),
 *     que colapsa a 128 b y reduce por tabla, idéntico al resto de backends.
 *   · crc_avx2_impl: CRC16_LOAD duplicado en el mismo scope producía
 *     redeclaración de w0..w3. Cada carga va en su propio bloque { }.
 *   · crc_armv8_impl: usaba crc_armv8_tail64(), función inexistente. Se
 *     sustituye por crt_crc32cx(), definida unas líneas antes.
 *   · cpu_detect_arm: no rellenaba armv8_crypto. Ahora = isa_aes && isa_sha.
 *   · hw_caps_for_interface, tx_timestamp_ns, crc32c_active_backend:
 *     recuperan el atributo API para coincidir con la cabecera y no quedar
 *     ocultas bajo -fvisibility=hidden.
 */
#include "hwaccel.h"

#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdatomic.h>
#include <pthread.h>
#include <time.h>

#include <net/if.h>   /* IFNAMSIZ: portable (Linux y Darwin) */

#if defined(__linux__)
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <linux/ethtool.h>
#include <linux/sockios.h>
#include <linux/net_tstamp.h>
#endif

#if TUX_PLATFORM_APPLE
/* Darwin: sysctlbyname() sustituye a getauxval() (ver cpu_detect_arm) y a
 * /proc/cpuinfo para la identidad de la CPU. Sólo se usa en la fase de init;
 * 0 asignaciones en el camino caliente. */
#include <sys/sysctl.h>
#endif

/* ------------------------------------------------------------------ */
/* Configuración de compilación                                        */
/* ------------------------------------------------------------------ */

#ifndef TUXWARP_RS_TILE
#define TUXWARP_RS_TILE 256u
#endif

#ifndef TUXWARP_RS_DECODE_VERIFY
#define TUXWARP_RS_DECODE_VERIFY 1
#endif

#ifndef TUXWARP_HWACCEL_MINIMAL
#define TUXWARP_HWACCEL_MINIMAL 0
#endif

#ifndef API
#define API
#endif

#define CRT_ALIGNED(n) __attribute__((aligned(n)))
#define CRT_LIKELY(x)   __builtin_expect(!!(x), 1)
#define CRT_UNLIKELY(x) __builtin_expect(!!(x), 0)

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#include <nmmintrin.h>
#include <cpuid.h>
#define CRT_X86 1
#else
#define CRT_X86 0
#endif

#if defined(__aarch64__)
#include <arm_neon.h>
#define CRT_ARM64 1
#define CRT_ARM32 0
#define CRT_NEON  1
#elif defined(__arm__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
#include <arm_neon.h>
#define CRT_ARM64 0
#define CRT_ARM32 1
#define CRT_NEON  1
#else
#define CRT_ARM64 0
#define CRT_ARM32 0
#define CRT_NEON  0
#endif

/* RISC-V 64 (RV64). No tiene instrucción CRC: la ruta acelerada es la
 * multiplicación sin acarreo Zbc (clmul/clmulh) con plegado, idéntica en
 * estructura a PCLMULQDQ/VPCLMULQDQ. La detección es en tiempo de ejecución
 * (riscv_hwprobe); la compilación del backend Zbc sólo se realiza si la
 * herramienta habilita la extensión (__riscv_zbc), de modo que el binario
 * base rv64gc siga siendo portable entre núcleos sin Zbc. */
#if defined(__riscv) && (__riscv_xlen == 64)
#define CRT_RV64 1
#else
#define CRT_RV64 0
#endif

/* El backend Zbc (clmul/clmulh) SÓLO se compila cuando la herramienta habilita
 * la extensión (p. ej. -march=rv64gc_zbc ⇒ __riscv_zbc). De este modo el
 * binario base rv64gc no contiene instrucciones Zbc y es portable entre núcleos
 * que no las exponen; la detección runtime (riscv_hwprobe / /proc/cpuinfo)
 * sólo activa la ruta si la CPU las expone. */
#if CRT_RV64 && defined(__riscv_zbc)
#define CRT_RV_ZBC 1
#else
#define CRT_RV_ZBC 0
#endif

#if (CRT_ARM64 || CRT_ARM32) && !TUX_PLATFORM_APPLE
#include <sys/auxv.h>
#ifndef HWCAP_CRC32
#define HWCAP_CRC32 (1UL << 7)
#endif
#ifndef HWCAP_AES
#define HWCAP_AES (1UL << 3)
#endif
#ifndef HWCAP_SHA2
#define HWCAP_SHA2 (1UL << 6)
#endif
#ifndef HWCAP_NEON
#define HWCAP_NEON (1UL << 12)
#endif
#endif

#if CRT_RV64 && defined(__linux__) && !TUX_PLATFORM_APPLE
/* Detección de extensiones RISC-V en tiempo de ejecución. `riscv_hwprobe`
 * (Linux 6.4+) es la vía autoritativa; se usa sólo si kernel y headers la
 * exponen. El respaldo es el campo `isa` de /proc/cpuinfo (ver
 * cpu_detect_riscv). */
#include <sys/syscall.h>
#if defined(__has_include)
#if __has_include(<asm/hwprobe.h>)
#include <asm/hwprobe.h>
#endif
#endif
#endif

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__)
#error "hwaccel.c requiere little-endian"
#endif
_Static_assert(sizeof(uint32_t) == 4u && sizeof(uint64_t) == 8u, "anchos enteros");
_Static_assert(RS_MAX_N >= 2u && RS_MAX_N <= 255u,
               "RS_MAX_N debe estar en [2,255] (Cauchy sobre GF(2^8))");
_Static_assert(TUXWARP_RS_TILE >= 16u, "tile demasiado pequeno para SIMD");

#ifndef RS_MAX_D
#define RS_MAX_D (RS_MAX_N / 2u)
#endif

/* ================================================================== */
/* 1. Estado de despacho y arranque                                    */
/* ================================================================== */

typedef uint32_t (*crc_raw_fn)(uint32_t seed, const void* data, size_t len);
typedef void (*gf_muladd_fn)(uint8_t c, const uint8_t* src, uint8_t* dst, size_t len);

static CRT_ALIGNED(64) _Atomic(crc_raw_fn)  s_crc_fn;   /* CRC-32C (heredado) */
static CRT_ALIGNED(64) _Atomic(crc_raw_fn)  s_c32e_fn;  /* CRC-32/IEEE 802.3  */
/* Despacho CRC-32/IEEE por longitud (CRC de la PDU EtherTux). La cabecera
 * EtherTux (26 B) y las cargas cortas son más baratas con SWAR (slice-by-8 /
 * slice-by-16 / AVX2) mientras que la MTU completa lo es con plegado
 * carry-less (PCLMULQDQ / PMULL / Zbc); entre ambos hay una banda media donde
 * una ruta ancha por SWAR puede batir a las dos. Para maximizar el rendimiento
 * de CADA arquitectura se miden hasta TRES regímenes en init() y se congelan
 * dos umbrales: `crossover` (corta->media, 0 = sin banda corta) y
 * `crossover2` (media->grande, 0 = sin banda media). Banda de cada longitud:
 *   len <  crossover          -> small_fn   (ruta corta)
 *   crossover <= len < cross2 -> mid_fn     (ruta media; si cross2 == 0, grande)
 *   len >= crossover2         -> s_c32e_fn  (ruta grande, también centinela)
 * Todas las rutas son bit-exactas: sólo cambia CUÁL se invoca. */
static CRT_ALIGNED(64) _Atomic(crc_raw_fn)  s_c32e_small_fn;  /* régimen corto */
static CRT_ALIGNED(64) _Atomic(crc_raw_fn)  s_c32e_mid_fn;    /* régimen medio */
static _Atomic(size_t)       s_c32e_crossover;  /* corta->media (0 = sin corta) */
static _Atomic(size_t)       s_c32e_crossover2; /* media->grande (0 = sin media) */
static _Atomic(const char*)  s_c32e_small_name;
static _Atomic(const char*)  s_c32e_mid_name;
static CRT_ALIGNED(64) _Atomic(gf_muladd_fn) s_gf_fn;
static _Atomic(const char*) s_crc_name;
static _Atomic(const char*) s_c32e_name;
static const char*          s_gf_name = "scalar";

static hw_caps_t      s_caps;
static pthread_once_t s_init_once = PTHREAD_ONCE_INIT;

static void init_all(void);

static void init_slow(void) {
    (void)pthread_once(&s_init_once, init_all);
}

static inline void ensure_init(void) {
    if (CRT_UNLIKELY(atomic_load_explicit(&s_crc_fn, memory_order_acquire) == NULL)) {
        init_slow();
    }
}

/* ================================================================== */
/* 2. CRC-32C: tablas estáticas y operadores de salto                  */
/* ================================================================== */

static CRT_ALIGNED(64) uint32_t s_crc_tab[8][256];
static CRT_ALIGNED(64) uint32_t s_crc16_tab[16][256];

static CRT_ALIGNED(64) uint32_t s_skip64[8][16];
static CRT_ALIGNED(64) uint32_t s_skip128[8][16];
static CRT_ALIGNED(64) uint32_t s_skip192[8][16];
static CRT_ALIGNED(64) uint32_t s_skip256[8][16];
static CRT_ALIGNED(64) uint32_t s_skip512[8][16];
static CRT_ALIGNED(64) uint32_t s_skip768[8][16];

static void crc_init(void) {
    for (uint32_t i = 0; i < 256u; i++) {
        uint32_t crc = i;
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0x82F63B78u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
        s_crc_tab[0][i] = crc;
    }
    for (unsigned t = 1; t < 8u; t++) {
        for (unsigned i = 0; i < 256u; i++) {
            uint32_t prev = s_crc_tab[t - 1][i];
            s_crc_tab[t][i] = (prev >> 8) ^ s_crc_tab[0][prev & 0xFFu];
        }
    }
}

static void crc16_init(void) {
    memcpy(s_crc16_tab, s_crc_tab, sizeof(s_crc_tab));
    for (unsigned t = 8; t < 16u; t++) {
        for (unsigned i = 0; i < 256u; i++) {
            uint32_t prev = s_crc16_tab[t - 1][i];
            s_crc16_tab[t][i] = (prev >> 8) ^ s_crc_tab[0][prev & 0xFFu];
        }
    }
}

static uint32_t crc_advance_bytes(uint32_t crc, size_t n) {
    while (n-- > 0u) crc = (crc >> 8) ^ s_crc_tab[0][crc & 0xFFu];
    return crc;
}

static void crc_build_skip(uint32_t tab[8][16], size_t n) {
    uint32_t bitval[32];
    for (int j = 0; j < 32; j++) bitval[j] = crc_advance_bytes(1u << j, n);
    for (int i = 0; i < 8; i++) {
        for (int v = 0; v < 16; v++) {
            uint32_t acc = 0;
            for (int b = 0; b < 4; b++) {
                if (v & (1 << b)) acc ^= bitval[4 * i + b];
            }
            tab[i][v] = acc;
        }
    }
}

static CRT_ALIGNED(64) uint32_t s_skip1024[8][16];
static CRT_ALIGNED(64) uint32_t s_skip2048[8][16];
static CRT_ALIGNED(64) uint32_t s_skip3072[8][16];

static inline uint32_t crc_skip(uint32_t crc, const uint32_t tab[8][16]) {
    return tab[0][ crc        & 0xFu] ^ tab[1][(crc >>  4) & 0xFu]
         ^ tab[2][(crc >>  8) & 0xFu] ^ tab[3][(crc >> 12) & 0xFu]
         ^ tab[4][(crc >> 16) & 0xFu] ^ tab[5][(crc >> 20) & 0xFu]
         ^ tab[6][(crc >> 24) & 0xFu] ^ tab[7][(crc >> 28) & 0xFu];
}

/* ================================================================== */
/* 3. CRC-32C: backends software                                       */
/* ================================================================== */

static uint32_t crc_ref_raw(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    while (len >= 8u) {
        uint32_t one, two;
        memcpy(&one, p, 4);
        memcpy(&two, p + 4, 4);
        one ^= crc;
        crc = s_crc_tab[7][ one        & 0xFFu] ^ s_crc_tab[6][(one >>  8) & 0xFFu]
            ^ s_crc_tab[5][(one >> 16) & 0xFFu] ^ s_crc_tab[4][(one >> 24) & 0xFFu]
            ^ s_crc_tab[3][ two        & 0xFFu] ^ s_crc_tab[2][(two >>  8) & 0xFFu]
            ^ s_crc_tab[1][(two >> 16) & 0xFFu] ^ s_crc_tab[0][(two >> 24) & 0xFFu];
        p += 8; len -= 8u;
    }
    while (len-- > 0u) crc = (crc >> 8) ^ s_crc_tab[0][(crc ^ *p++) & 0xFFu];
    return crc;
}

#define CRC16_COMBINE(w0, w1, w2, w3) ( \
    s_crc16_tab[15][(w0)        & 0xFFu] ^ s_crc16_tab[14][((w0) >>  8) & 0xFFu] ^ \
    s_crc16_tab[13][((w0) >> 16) & 0xFFu] ^ s_crc16_tab[12][((w0) >> 24) & 0xFFu] ^ \
    s_crc16_tab[11][(w1)        & 0xFFu] ^ s_crc16_tab[10][((w1) >>  8) & 0xFFu] ^ \
    s_crc16_tab[ 9][((w1) >> 16) & 0xFFu] ^ s_crc16_tab[ 8][((w1) >> 24) & 0xFFu] ^ \
    s_crc16_tab[ 7][(w2)        & 0xFFu] ^ s_crc16_tab[ 6][((w2) >>  8) & 0xFFu] ^ \
    s_crc16_tab[ 5][((w2) >> 16) & 0xFFu] ^ s_crc16_tab[ 4][((w2) >> 24) & 0xFFu] ^ \
    s_crc16_tab[ 3][(w3)        & 0xFFu] ^ s_crc16_tab[ 2][((w3) >>  8) & 0xFFu] ^ \
    s_crc16_tab[ 1][((w3) >> 16) & 0xFFu] ^ s_crc16_tab[ 0][((w3) >> 24) & 0xFFu])

#define CRC16_LOAD(p)                                   \
    uint32_t w0, w1, w2, w3;                            \
    memcpy(&w0, (p),      4); memcpy(&w1, (p) + 4,  4); \
    memcpy(&w2, (p) + 8,  4); memcpy(&w3, (p) + 12, 4)

static uint32_t crc_sw16_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    while (len >= 16u) {
        CRC16_LOAD(p);
        w0 ^= crc;
        crc = CRC16_COMBINE(w0, w1, w2, w3);
        p += 16; len -= 16u;
    }
    while (len-- > 0u) crc = (crc >> 8) ^ s_crc_tab[0][(crc ^ *p++) & 0xFFu];
    return crc;
}

/* ================================================================== */
/* 3b. CRC-32/IEEE 802.3: tablas estáticas y backends software         */
/* ================================================================== */
/*
 * CRC-32 "Ethernet/zlib": polinomio reflejado 0xEDB88320, init 0xFFFFFFFF,
 * xorout 0xFFFFFFFF. Es el CRC que aceleran por hardware la inmensa mayoría
 * de MCUs (periférico CRC de STM32/ESP32/nRF/RP2040 con el polinomio fijo
 * 0x04C11DB7 reflejado), por lo que sustituye al CRC-32C en la PDU EtherTux:
 * el mismo valor puede calcularse en el firmware de un nodo a coste ~0.
 *
 * Semántica de registro idéntica a la del CRC-32C interno: `seed` y salida
 * son el REGISTRO (sin inversión inicial ni final), de modo que es
 * encadenable y bit-exacto entre todos los backends. La API pública
 * (crc32) aplica init/xorout 0xFFFFFFFF.
 */

#define CRC32E_POLY_REFLECTED 0xEDB88320u

static CRT_ALIGNED(64) uint32_t s_c32e_tab[16][256];

static void crc32e_init(void) {
    for (uint32_t i = 0; i < 256u; i++) {
        uint32_t crc = i;
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (CRC32E_POLY_REFLECTED &
                                (uint32_t)(-(int32_t)(crc & 1u)));
        }
        s_c32e_tab[0][i] = crc;
    }
    for (unsigned t = 1; t < 16u; t++) {
        for (unsigned i = 0; i < 256u; i++) {
            uint32_t prev = s_c32e_tab[t - 1][i];
            s_c32e_tab[t][i] = (prev >> 8) ^ s_c32e_tab[0][prev & 0xFFu];
        }
    }
}

/* Referencia CRC-32/IEEE: slice-by-8, siempre disponible. */
static uint32_t crc32e_ref_raw(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    while (len >= 8u) {
        uint32_t one, two;
        memcpy(&one, p, 4);
        memcpy(&two, p + 4, 4);
        one ^= crc;
        crc = s_c32e_tab[7][ one        & 0xFFu] ^ s_c32e_tab[6][(one >>  8) & 0xFFu]
            ^ s_c32e_tab[5][(one >> 16) & 0xFFu] ^ s_c32e_tab[4][(one >> 24) & 0xFFu]
            ^ s_c32e_tab[3][ two        & 0xFFu] ^ s_c32e_tab[2][(two >>  8) & 0xFFu]
            ^ s_c32e_tab[1][(two >> 16) & 0xFFu] ^ s_c32e_tab[0][(two >> 24) & 0xFFu];
        p += 8; len -= 8u;
    }
    while (len-- > 0u) crc = (crc >> 8) ^ s_c32e_tab[0][(crc ^ *p++) & 0xFFu];
    return crc;
}

#define CRC16_COMBINE_E(w0, w1, w2, w3) ( \
    s_c32e_tab[15][(w0)        & 0xFFu] ^ s_c32e_tab[14][((w0) >>  8) & 0xFFu] ^ \
    s_c32e_tab[13][((w0) >> 16) & 0xFFu] ^ s_c32e_tab[12][((w0) >> 24) & 0xFFu] ^ \
    s_c32e_tab[11][(w1)        & 0xFFu] ^ s_c32e_tab[10][((w1) >>  8) & 0xFFu] ^ \
    s_c32e_tab[ 9][((w1) >> 16) & 0xFFu] ^ s_c32e_tab[ 8][((w1) >> 24) & 0xFFu] ^ \
    s_c32e_tab[ 7][(w2)        & 0xFFu] ^ s_c32e_tab[ 6][((w2) >>  8) & 0xFFu] ^ \
    s_c32e_tab[ 5][((w2) >> 16) & 0xFFu] ^ s_c32e_tab[ 4][((w2) >> 24) & 0xFFu] ^ \
    s_c32e_tab[ 3][(w3)        & 0xFFu] ^ s_c32e_tab[ 2][((w3) >>  8) & 0xFFu] ^ \
    s_c32e_tab[ 1][((w3) >> 16) & 0xFFu] ^ s_c32e_tab[ 0][((w3) >> 24) & 0xFFu])

static uint32_t crc32e_sw16_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    while (len >= 16u) {
        CRC16_LOAD(p);
        w0 ^= crc;
        crc = CRC16_COMBINE_E(w0, w1, w2, w3);
        p += 16; len -= 16u;
    }
    while (len-- > 0u) crc = (crc >> 8) ^ s_c32e_tab[0][(crc ^ *p++) & 0xFFu];
    return crc;
}

#if CRT_NEON
static uint32_t crc_neon_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    while (len >= 16u) {
        __builtin_prefetch(p + 64, 0, 3);
        uint32x4_t v = vreinterpretq_u32_u8(vld1q_u8(p));
        uint32_t w0 = vgetq_lane_u32(v, 0) ^ crc;
        uint32_t w1 = vgetq_lane_u32(v, 1);
        uint32_t w2 = vgetq_lane_u32(v, 2);
        uint32_t w3 = vgetq_lane_u32(v, 3);
        crc = CRC16_COMBINE(w0, w1, w2, w3);
        p += 16; len -= 16u;
    }
    while (len-- > 0u) crc = (crc >> 8) ^ s_crc_tab[0][(crc ^ *p++) & 0xFFu];
    return crc;
}

/* CRC-32/IEEE slice-by-16 con carga vectorial de 16 B (NEON). */
static uint32_t crc32e_neon_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    while (len >= 16u) {
        __builtin_prefetch(p + 64, 0, 3);
        uint32x4_t v = vreinterpretq_u32_u8(vld1q_u8(p));
        uint32_t w0 = vgetq_lane_u32(v, 0) ^ crc;
        uint32_t w1 = vgetq_lane_u32(v, 1);
        uint32_t w2 = vgetq_lane_u32(v, 2);
        uint32_t w3 = vgetq_lane_u32(v, 3);
        crc = CRC16_COMBINE_E(w0, w1, w2, w3);
        p += 16; len -= 16u;
    }
    while (len-- > 0u) crc = (crc >> 8) ^ s_c32e_tab[0][(crc ^ *p++) & 0xFFu];
    return crc;
}
#endif

/* ================================================================== */
/* 4. CRC-32C: backends hardware (4 lanes contiguos por superbloque)   */
/* ================================================================== */
/*
 * Superbloque de 4·LANE bytes. Lane i cubre [i·LANE, (i+1)·LANE).
 *   c0 = U(crc, L0);  c1..c3 = U(0, Li)
 *   crc' = L(c0, 3·LANE) ^ L(c1, 2·LANE) ^ L(c2, LANE) ^ c3
 * Saltos CONSTANTES (tablas precalculadas): sin idiv, sin matrices, sin
 * dependencia de la longitud total. Idéntico resultado que la referencia.
 */
#define CRC4_SUPERBLOCK(p, crc, LANE, T3, T2, T1) do {                       \
    uint32_t c0_ = (crc), c1_ = 0u, c2_ = 0u, c3_ = 0u;                      \
    const uint8_t* q0_ = (p);                                               \
    const uint8_t* q1_ = (p) + (LANE);                                      \
    const uint8_t* q2_ = (p) + 2u * (LANE);                                 \
    const uint8_t* q3_ = (p) + 3u * (LANE);                                 \
    for (size_t b_ = 0; b_ < (LANE); b_ += 8u) {                            \
        uint64_t v0_, v1_, v2_, v3_;                                        \
        memcpy(&v0_, q0_ + b_, 8); memcpy(&v1_, q1_ + b_, 8);               \
        memcpy(&v2_, q2_ + b_, 8); memcpy(&v3_, q3_ + b_, 8);               \
        c0_ = CRC_HW_U64(c0_, v0_); c1_ = CRC_HW_U64(c1_, v1_);             \
        c2_ = CRC_HW_U64(c2_, v2_); c3_ = CRC_HW_U64(c3_, v3_);             \
    }                                                                       \
    (crc) = crc_skip(c0_, (const uint32_t (*)[16])(T3))                     \
          ^ crc_skip(c1_, (const uint32_t (*)[16])(T2))                     \
          ^ crc_skip(c2_, (const uint32_t (*)[16])(T1)) ^ c3_;             \
} while (0)

/* Constantes de plegado carry-less del CRC-32/IEEE 802.3 (idénticas a las del
 * CRC-32/Ethernet de referencia ultracrc.c: CRC32E_K16_* / CRC32E_K64_*). Son
 * los restos reflejados de x^(128+32) y x^(64·8+32) módulo el polinomio IEEE
 * 0x04C11DB7. Se definen a nivel común (fuera de `#if CRT_X86`) porque las usan
 * tanto el plegado PCLMULQDQ (x86-64) como el PMULL (AArch64 +crypto). */
#define CRC32E_K16_LO 0xAE689191u
#define CRC32E_K16_HI 0xCCAA009Eu
#define CRC32E_K64_LO 0x8F352D95u
#define CRC32E_K64_HI 0x1D9513D7u

#if CRT_X86

#define CRC_HW_U64(acc, w) ((uint32_t)_mm_crc32_u64((uint64_t)(acc), (w)))

__attribute__((target("sse4.2")))
static uint32_t crc_sse42_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;

    /* Optimized: 4096-byte superbloques for better ILP and prefetch */
    while (len >= 4096u) {
        __builtin_prefetch(p + 4096, 0, 3);
        CRC4_SUPERBLOCK(p, crc, 1024u, s_skip3072, s_skip2048, s_skip1024);
        p += 4096u; len -= 4096u;
    }
    while (len >= 1024u) {
        __builtin_prefetch(p + 1024, 0, 3);
        CRC4_SUPERBLOCK(p, crc, 256u, s_skip768, s_skip512, s_skip256);
        p += 1024u; len -= 1024u;
    }
    while (len >= 256u) {
        CRC4_SUPERBLOCK(p, crc, 64u, s_skip192, s_skip128, s_skip64);
        p += 256u; len -= 256u;
    }
    /* Unrolled 64-byte loop (8x 8-byte) for better ILP on Zen 2 */
    while (len >= 64u) {
        uint64_t w0; memcpy(&w0, p, 8);
        uint64_t w1; memcpy(&w1, p + 8, 8);
        uint64_t w2; memcpy(&w2, p + 16, 8);
        uint64_t w3; memcpy(&w3, p + 24, 8);
        uint64_t w4; memcpy(&w4, p + 32, 8);
        uint64_t w5; memcpy(&w5, p + 40, 8);
        uint64_t w6; memcpy(&w6, p + 48, 8);
        uint64_t w7; memcpy(&w7, p + 56, 8);
        crc = CRC_HW_U64(crc, w0);
        crc = CRC_HW_U64(crc, w1);
        crc = CRC_HW_U64(crc, w2);
        crc = CRC_HW_U64(crc, w3);
        crc = CRC_HW_U64(crc, w4);
        crc = CRC_HW_U64(crc, w5);
        crc = CRC_HW_U64(crc, w6);
        crc = CRC_HW_U64(crc, w7);
        p += 64; len -= 64u;
    }
    while (len >= 8u) {
        uint64_t w; memcpy(&w, p, 8);
        crc = CRC_HW_U64(crc, w);
        p += 8; len -= 8u;
    }
    if (len >= 4u) { uint32_t w; memcpy(&w, p, 4); crc = _mm_crc32_u32(crc, w); p += 4; len -= 4u; }
    if (len >= 2u) { uint16_t w; memcpy(&w, p, 2); crc = _mm_crc32_u16(crc, w); p += 2; len -= 2u; }
    if (len)       { crc = _mm_crc32_u8(crc, *p); }
    return crc;
}

/* ---- Plegado carry-less (PCLMULQDQ), 4 vías × 128 b ----------------- *
 * CRC-32C por plegado de polinomios con reducción Barret mediante la
 * tabla slice-by-16 ya presente (s_crc16_tab). Las constantes k16/k64 son
 * los restos reflejados de x^(128+32) y x^(64·8+32) módulo el polinomio
 * Castagnoli (0x1EDC6F41), es decir, los mismos valores que usa el CRC-32C
 * de referencia (ultracrc.c: CRC32C_K16_* / CRC32C_K64_*).
 *
 * Semántica de registro idéntica a crc_ref_raw(): sin inversión inicial ni
 * final, por lo que el resultado es bit-exacto con el resto de backends y
 * con la PDU EtherTux (et_crc). Sólo requiere SSE4.1 + PCLMULQDQ, presentes
 * en todo x86-64 comercializado desde 2010.
 *
 * WCET por iteración del bucle principal (64 B): 8 CLMULQDQ + 8 XOR; las
 * cuatro vías son independientes, ocultando la latencia de la multiplicación
 * sin dependencia de datos entre iteraciones. */
#define CRC32C_K16_LO 0xF20C0DFEu
#define CRC32C_K16_HI 0x493C7D27u
#define CRC32C_K64_LO 0x740EEF02u
#define CRC32C_K64_HI 0x9E4ADDF8u

__attribute__((target("pclmul,sse4.1,sse2")))
static inline __m128i crc_foldstep(__m128i x, __m128i k, __m128i d) {
    return _mm_xor_si128(
        _mm_xor_si128(_mm_clmulepi64_si128(x, k, 0x00),
                      _mm_clmulepi64_si128(x, k, 0x11)), d);
}

__attribute__((target("pclmul,sse4.1,sse2")))
static uint32_t crc_pclmul_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    const __m128i k = _mm_set_epi64x((long long)CRC32C_K16_HI,
                                     (long long)CRC32C_K16_LO);

    if (len >= 64u) {
        const __m128i kL = _mm_set_epi64x((long long)CRC32C_K64_HI,
                                          (long long)CRC32C_K64_LO);
        const __m128i z  = _mm_setzero_si128();
        __m128i x0 = _mm_xor_si128(_mm_loadu_si128((const __m128i*)(p)),
                                   _mm_cvtsi32_si128((int)crc));
        __m128i x1 = _mm_loadu_si128((const __m128i*)(p + 16));
        __m128i x2 = _mm_loadu_si128((const __m128i*)(p + 32));
        __m128i x3 = _mm_loadu_si128((const __m128i*)(p + 48));
        p += 64u; len -= 64u;
        while (len >= 64u) {
            __builtin_prefetch(p + 256, 0, 3);
            x0 = crc_foldstep(x0, kL, _mm_loadu_si128((const __m128i*)(p)));
            x1 = crc_foldstep(x1, kL, _mm_loadu_si128((const __m128i*)(p + 16)));
            x2 = crc_foldstep(x2, kL, _mm_loadu_si128((const __m128i*)(p + 32)));
            x3 = crc_foldstep(x3, kL, _mm_loadu_si128((const __m128i*)(p + 48)));
            p += 64u; len -= 64u;
        }
        /* Colapso de los 4 carriles a 128 b (3+2+1 plegados intermedios). */
        x0 = crc_foldstep(x0, k, z);
        x0 = crc_foldstep(x0, k, z);
        x0 = crc_foldstep(x0, k, z);
        x1 = crc_foldstep(x1, k, z);
        x1 = crc_foldstep(x1, k, z);
        x2 = crc_foldstep(x2, k, z);
        const __m128i r = _mm_xor_si128(_mm_xor_si128(x0, x1),
                                        _mm_xor_si128(x2, x3));
        uint8_t b[16];
        _mm_storeu_si128((__m128i*)b, r);
        crc = crc_sw16_impl(0u, b, sizeof(b));   /* reducción por la tabla */
    } else if (len >= 16u) {
        __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i*)p),
                                  _mm_cvtsi32_si128((int)crc));
        p += 16u; len -= 16u;
        while (len >= 16u) {
            x = crc_foldstep(x, k, _mm_loadu_si128((const __m128i*)p));
            p += 16u; len -= 16u;
        }
        uint8_t b[16];
        _mm_storeu_si128((__m128i*)b, x);
        crc = crc_sw16_impl(0u, b, sizeof(b));
    }
    return crc_sw16_impl(crc, p, len);           /* cola < 16 B */
}

/* AVX-512 + VPCLMULQDQ: 4 carriles de 128 b plegados dentro de 512 b
 * (64 B por iteración, 2 CLMULQDQ por iteración en lugar de 8). Se compila
 * SIEMPRE (la ISA se aísla en una función con target attribute) para que el
 * binario base sea portable y el dispatch runtime decida en ejecución; se
 * valida contra la referencia antes de activarse, por lo que un fallo de
 * plegado nunca compromete la integridad (se descarta el backend). */
__attribute__((target("avx512f,avx512vl,vpclmulqdq,pclmul,sse4.1,sse2")))
static uint32_t crc_vpclmul_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    const __m128i k = _mm_set_epi64x((long long)CRC32C_K16_HI,
                                     (long long)CRC32C_K16_LO);

    if (len >= 64u) {
        const __m512i kL = _mm512_set_epi64(
            (long long)CRC32C_K64_HI, (long long)CRC32C_K64_LO,
            (long long)CRC32C_K64_HI, (long long)CRC32C_K64_LO,
            (long long)CRC32C_K64_HI, (long long)CRC32C_K64_LO,
            (long long)CRC32C_K64_HI, (long long)CRC32C_K64_LO);
        __m512i x = _mm512_xor_si512(_mm512_loadu_si512((const void*)p),
                                     _mm512_castsi128_si512(_mm_cvtsi32_si128((int)crc)));
        p += 64u; len -= 64u;
        while (len >= 64u) {
            __m512i t = _mm512_xor_si512(_mm512_clmulepi64_epi128(x, kL, 0x00),
                                         _mm512_clmulepi64_epi128(x, kL, 0x11));
            x = _mm512_xor_si512(t, _mm512_loadu_si512((const void*)p));
            p += 64u; len -= 64u;
        }
        const __m128i z = _mm_setzero_si128();
        __m128i x0 = crc_foldstep(_mm512_extracti32x4_epi32(x, 0), k, z);
        __m128i x1 = crc_foldstep(_mm512_extracti32x4_epi32(x, 1), k, z);
        __m128i x2 = crc_foldstep(_mm512_extracti32x4_epi32(x, 2), k, z);
        __m128i x3 = _mm512_extracti32x4_epi32(x, 3);
        x0 = crc_foldstep(x0, k, z);
        x0 = crc_foldstep(x0, k, z);
        x1 = crc_foldstep(x1, k, z);
        const __m128i r = _mm_xor_si128(_mm_xor_si128(x0, x1),
                                        _mm_xor_si128(x2, x3));
        uint8_t b[16];
        _mm_storeu_si128((__m128i*)b, r);
        crc = crc_sw16_impl(0u, b, sizeof(b));
    } else if (len >= 16u) {
        __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i*)p),
                                  _mm_cvtsi32_si128((int)crc));
        p += 16u; len -= 16u;
        while (len >= 16u) {
            x = crc_foldstep(x, k, _mm_loadu_si128((const __m128i*)p));
            p += 16u; len -= 16u;
        }
        uint8_t b[16];
        _mm_storeu_si128((__m128i*)b, x);
        crc = crc_sw16_impl(0u, b, sizeof(b));
    }
    return crc_sw16_impl(crc, p, len);
}

__attribute__((target("avx2")))
static uint32_t crc_avx2_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    while (len >= 32u) {
        __builtin_prefetch(p + 64, 0, 3);
        {
            CRC16_LOAD(p);
            w0 ^= crc;
            crc = CRC16_COMBINE(w0, w1, w2, w3);
        }
        {
            CRC16_LOAD(p + 16);
            w0 ^= crc;
            crc = CRC16_COMBINE(w0, w1, w2, w3);
        }
        p += 32; len -= 32u;
    }
    if (len >= 16u) {
        CRC16_LOAD(p);
        w0 ^= crc;
        crc = CRC16_COMBINE(w0, w1, w2, w3);
        p += 16; len -= 16u;
    }
    while (len-- > 0u) crc = (crc >> 8) ^ s_crc_tab[0][(crc ^ *p++) & 0xFFu];
    return crc;
}

/* ---- CRC-32/IEEE por plegado carry-less (PCLMULQDQ) ----------------- *
 * En x86-64 NO existe instrucción escalar para CRC-32/IEEE (la instrucción
 * `crc32` de SSE4.2 implementa Castagnoli), por lo que la ruta acelerada es
 * forzosamente el PLEGADO carry-less. Se reutiliza `crc_foldstep()` y la
 * tabla slice-by-16 `s_c32e_tab` para la reducción final.
 *
 * Las constantes k16/k64 son los restos reflejados de x^(128+32) y
 * x^(64·8+32) módulo el polinomio IEEE 802.3 (0x04C11DB7), idénticas a las
 * del CRC-32/Ethernet de referencia (ultracrc.c: CRC32E_K16_* / CRC32E_K64_*).
 *
 * Semántica de registro idéntica a crc32e_ref_raw(): sin inversión inicial
 * ni final, por lo que el resultado es bit-exacto con la referencia y con la
 * PDU EtherTux. Sólo requiere SSE4.1 + PCLMULQDQ (universal desde 2010). */
#define CRC32E_K16_LO 0xAE689191u
#define CRC32E_K16_HI 0xCCAA009Eu
#define CRC32E_K64_LO 0x8F352D95u
#define CRC32E_K64_HI 0x1D9513D7u

__attribute__((target("pclmul,sse4.1,sse2")))
static uint32_t crc32e_pclmul_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    const __m128i k = _mm_set_epi64x((long long)CRC32E_K16_HI,
                                     (long long)CRC32E_K16_LO);

    if (len >= 64u) {
        const __m128i kL = _mm_set_epi64x((long long)CRC32E_K64_HI,
                                          (long long)CRC32E_K64_LO);
        const __m128i z  = _mm_setzero_si128();
        __m128i x0 = _mm_xor_si128(_mm_loadu_si128((const __m128i*)(p)),
                                   _mm_cvtsi32_si128((int)crc));
        __m128i x1 = _mm_loadu_si128((const __m128i*)(p + 16));
        __m128i x2 = _mm_loadu_si128((const __m128i*)(p + 32));
        __m128i x3 = _mm_loadu_si128((const __m128i*)(p + 48));
        p += 64u; len -= 64u;
        while (len >= 64u) {
            __builtin_prefetch(p + 256, 0, 3);
            x0 = crc_foldstep(x0, kL, _mm_loadu_si128((const __m128i*)(p)));
            x1 = crc_foldstep(x1, kL, _mm_loadu_si128((const __m128i*)(p + 16)));
            x2 = crc_foldstep(x2, kL, _mm_loadu_si128((const __m128i*)(p + 32)));
            x3 = crc_foldstep(x3, kL, _mm_loadu_si128((const __m128i*)(p + 48)));
            p += 64u; len -= 64u;
        }
        x0 = crc_foldstep(x0, k, z);
        x0 = crc_foldstep(x0, k, z);
        x0 = crc_foldstep(x0, k, z);
        x1 = crc_foldstep(x1, k, z);
        x1 = crc_foldstep(x1, k, z);
        x2 = crc_foldstep(x2, k, z);
        const __m128i r = _mm_xor_si128(_mm_xor_si128(x0, x1),
                                        _mm_xor_si128(x2, x3));
        uint8_t b[16];
        _mm_storeu_si128((__m128i*)b, r);
        crc = crc32e_sw16_impl(0u, b, sizeof(b));
    } else if (len >= 16u) {
        __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i*)p),
                                  _mm_cvtsi32_si128((int)crc));
        p += 16u; len -= 16u;
        while (len >= 16u) {
            x = crc_foldstep(x, k, _mm_loadu_si128((const __m128i*)p));
            p += 16u; len -= 16u;
        }
        uint8_t b[16];
        _mm_storeu_si128((__m128i*)b, x);
        crc = crc32e_sw16_impl(0u, b, sizeof(b));
    }
    return crc32e_sw16_impl(crc, p, len);
}

__attribute__((target("avx512f,avx512vl,vpclmulqdq,pclmul,sse4.1,sse2")))
static uint32_t crc32e_vpclmul_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    const __m128i k = _mm_set_epi64x((long long)CRC32E_K16_HI,
                                     (long long)CRC32E_K16_LO);
    if (len >= 64u) {
        const __m512i kL = _mm512_set_epi64(
            (long long)CRC32E_K64_HI, (long long)CRC32E_K64_LO,
            (long long)CRC32E_K64_HI, (long long)CRC32E_K64_LO,
            (long long)CRC32E_K64_HI, (long long)CRC32E_K64_LO,
            (long long)CRC32E_K64_HI, (long long)CRC32E_K64_LO);
        __m512i x = _mm512_xor_si512(_mm512_loadu_si512((const void*)p),
                                     _mm512_castsi128_si512(_mm_cvtsi32_si128((int)crc)));
        p += 64u; len -= 64u;
        while (len >= 64u) {
            __m512i t = _mm512_xor_si512(_mm512_clmulepi64_epi128(x, kL, 0x00),
                                         _mm512_clmulepi64_epi128(x, kL, 0x11));
            x = _mm512_xor_si512(t, _mm512_loadu_si512((const void*)p));
            p += 64u; len -= 64u;
        }
        const __m128i z = _mm_setzero_si128();
        __m128i x0 = crc_foldstep(_mm512_extracti32x4_epi32(x, 0), k, z);
        __m128i x1 = crc_foldstep(_mm512_extracti32x4_epi32(x, 1), k, z);
        __m128i x2 = crc_foldstep(_mm512_extracti32x4_epi32(x, 2), k, z);
        __m128i x3 = _mm512_extracti32x4_epi32(x, 3);
        x0 = crc_foldstep(x0, k, z);
        x0 = crc_foldstep(x0, k, z);
        x1 = crc_foldstep(x1, k, z);
        const __m128i r = _mm_xor_si128(_mm_xor_si128(x0, x1),
                                        _mm_xor_si128(x2, x3));
        uint8_t b[16];
        _mm_storeu_si128((__m128i*)b, r);
        crc = crc32e_sw16_impl(0u, b, sizeof(b));
    } else if (len >= 16u) {
        __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i*)p),
                                  _mm_cvtsi32_si128((int)crc));
        p += 16u; len -= 16u;
        while (len >= 16u) {
            x = crc_foldstep(x, k, _mm_loadu_si128((const __m128i*)p));
            p += 16u; len -= 16u;
        }
        uint8_t b[16];
        _mm_storeu_si128((__m128i*)b, x);
        crc = crc32e_sw16_impl(0u, b, sizeof(b));
    }
    return crc32e_sw16_impl(crc, p, len);
}

__attribute__((target("avx2")))
static uint32_t crc32e_avx2_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    while (len >= 32u) {
        __builtin_prefetch(p + 64, 0, 3);
        {
            CRC16_LOAD(p);
            w0 ^= crc;
            crc = CRC16_COMBINE_E(w0, w1, w2, w3);
        }
        {
            CRC16_LOAD(p + 16);
            w0 ^= crc;
            crc = CRC16_COMBINE_E(w0, w1, w2, w3);
        }
        p += 32; len -= 32u;
    }
    if (len >= 16u) {
        CRC16_LOAD(p);
        w0 ^= crc;
        crc = CRC16_COMBINE_E(w0, w1, w2, w3);
        p += 16; len -= 16u;
    }
    while (len-- > 0u) crc = (crc >> 8) ^ s_c32e_tab[0][(crc ^ *p++) & 0xFFu];
    return crc;
}
#undef CRC_HW_U64
#endif /* CRT_X86 */

#if CRT_ARM64

#define CRT_CRC_TARGET __attribute__((target("arch=armv8-a+crc")))

CRT_CRC_TARGET static inline uint32_t crt_crc32cx(uint32_t c, uint64_t v) {
    uint32_t r; __asm__("crc32cx %w0, %w1, %x2" : "=r"(r) : "r"(c), "r"(v)); return r;
}
CRT_CRC_TARGET static inline uint32_t crt_crc32cw(uint32_t c, uint32_t v) {
    uint32_t r; __asm__("crc32cw %w0, %w1, %w2" : "=r"(r) : "r"(c), "r"(v)); return r;
}
CRT_CRC_TARGET static inline uint32_t crt_crc32ch(uint32_t c, uint32_t v) {
    uint32_t r; __asm__("crc32ch %w0, %w1, %w2" : "=r"(r) : "r"(c), "r"(v)); return r;
}
CRT_CRC_TARGET static inline uint32_t crt_crc32cb(uint32_t c, uint32_t v) {
    uint32_t r; __asm__("crc32cb %w0, %w1, %w2" : "=r"(r) : "r"(c), "r"(v)); return r;
}

#define CRC_HW_U64(acc, w) crt_crc32cx((acc), (w))

CRT_CRC_TARGET
static uint32_t crc_armv8_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;

    /* Optimized: 4096-byte superbloques for better ILP and prefetch */
    while (len >= 4096u) {
        __builtin_prefetch(p + 4096, 0, 3);
        CRC4_SUPERBLOCK(p, crc, 1024u, s_skip3072, s_skip2048, s_skip1024);
        p += 4096u; len -= 4096u;
    }
    while (len >= 1024u) {
        __builtin_prefetch(p + 1024, 0, 3);
        CRC4_SUPERBLOCK(p, crc, 256u, s_skip768, s_skip512, s_skip256);
        p += 1024u; len -= 1024u;
    }
    while (len >= 256u) {
        CRC4_SUPERBLOCK(p, crc, 64u, s_skip192, s_skip128, s_skip64);
        p += 256u; len -= 256u;
    }
    /* Unrolled 64-byte loop (8x 8-byte) for better ILP */
    while (len >= 64u) {
        uint64_t w0; memcpy(&w0, p, 8);
        uint64_t w1; memcpy(&w1, p + 8, 8);
        uint64_t w2; memcpy(&w2, p + 16, 8);
        uint64_t w3; memcpy(&w3, p + 24, 8);
        uint64_t w4; memcpy(&w4, p + 32, 8);
        uint64_t w5; memcpy(&w5, p + 40, 8);
        uint64_t w6; memcpy(&w6, p + 48, 8);
        uint64_t w7; memcpy(&w7, p + 56, 8);
        crc = crt_crc32cx(crc, w0);
        crc = crt_crc32cx(crc, w1);
        crc = crt_crc32cx(crc, w2);
        crc = crt_crc32cx(crc, w3);
        crc = crt_crc32cx(crc, w4);
        crc = crt_crc32cx(crc, w5);
        crc = crt_crc32cx(crc, w6);
        crc = crt_crc32cx(crc, w7);
        p += 64; len -= 64u;
    }
    while (len >= 8u) {
        uint64_t w; memcpy(&w, p, 8);
        crc = crt_crc32cx(crc, w);
        p += 8; len -= 8u;
    }
    if (len >= 4u) { uint32_t w; memcpy(&w, p, 4); crc = crt_crc32cw(crc, w); p += 4; len -= 4u; }
    if (len >= 2u) { uint16_t w; memcpy(&w, p, 2); crc = crt_crc32ch(crc, w); p += 2; len -= 2u; }
    if (len)       { crc = crt_crc32cb(crc, *p); }
    return crc;
}

/* ---- CRC-32/IEEE por INSTRUCCIÓN CRC de ARMv8-A --------------------- *
 * `crc32b/h/w/x` son la variante IEEE 802.3 (a diferencia de
 * `crc32cb/cw/cx`, que son Castagnoli). Forman parte de la misma extensión
 * `+crc`, por lo que se usan con el mismo target que el CRC-32C. */
CRT_CRC_TARGET static inline uint32_t crt_crc32xd(uint32_t c, uint64_t v) {
    uint32_t r; __asm__("crc32x %w0, %w1, %x2" : "=r"(r) : "r"(c), "r"(v)); return r;
}
CRT_CRC_TARGET static inline uint32_t crt_crc32xw(uint32_t c, uint32_t v) {
    uint32_t r; __asm__("crc32w %w0, %w1, %w2" : "=r"(r) : "r"(c), "r"(v)); return r;
}
CRT_CRC_TARGET static inline uint32_t crt_crc32xh(uint32_t c, uint32_t v) {
    uint32_t r; __asm__("crc32h %w0, %w1, %w2" : "=r"(r) : "r"(c), "r"(v)); return r;
}
CRT_CRC_TARGET static inline uint32_t crt_crc32xb(uint32_t c, uint32_t v) {
    uint32_t r; __asm__("crc32b %w0, %w1, %w2" : "=r"(r) : "r"(c), "r"(v)); return r;
}

CRT_CRC_TARGET
static uint32_t crc32e_armv8_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    while (len >= 64u) {
        __builtin_prefetch(p + 256, 0, 3);
        uint64_t w0, w1, w2, w3, w4, w5, w6, w7;
        memcpy(&w0, p,      8); memcpy(&w1, p +  8, 8);
        memcpy(&w2, p + 16, 8); memcpy(&w3, p + 24, 8);
        memcpy(&w4, p + 32, 8); memcpy(&w5, p + 40, 8);
        memcpy(&w6, p + 48, 8); memcpy(&w7, p + 56, 8);
        crc = crt_crc32xd(crc, w0);
        crc = crt_crc32xd(crc, w1);
        crc = crt_crc32xd(crc, w2);
        crc = crt_crc32xd(crc, w3);
        crc = crt_crc32xd(crc, w4);
        crc = crt_crc32xd(crc, w5);
        crc = crt_crc32xd(crc, w6);
        crc = crt_crc32xd(crc, w7);
        p += 64; len -= 64u;
    }
    while (len >= 8u) {
        uint64_t w; memcpy(&w, p, 8);
        crc = crt_crc32xd(crc, w);
        p += 8; len -= 8u;
    }
    if (len >= 4u) { uint32_t w; memcpy(&w, p, 4); crc = crt_crc32xw(crc, w); p += 4; len -= 4u; }
    if (len >= 2u) { uint16_t w; memcpy(&w, p, 2); crc = crt_crc32xh(crc, w); p += 2; len -= 2u; }
    if (len)       { crc = crt_crc32xb(crc, *p); }
    return crc;
}

/* ---- CRC-32/IEEE por plegado PMULL (vmull_p64) ---------------------- *
 * Se compila SIEMPRE, aislado con target("arch=armv8-a+crypto"), para que el
 * binario base sea portable; el dispatch runtime decide en ejecución. La
 * disponibilidad se comprueba con AES && SHA2 (implica PMULL en todos los
 * núcleos ARMv8 con la extensión crypto). Reutiliza la reducción
 * equivalente a `crc_foldstep` con NEON nativo. */
#define CRT_CRYPTO_TARGET __attribute__((target("arch=armv8-a+crypto")))
CRT_CRYPTO_TARGET
static inline uint64x2_t crc32e_pmull_step(uint64x2_t x, uint64x2_t k, uint64x2_t d) {
    /* vmull_p64 devuelve poly128_t (unsigned __int128) y no un vector: hay
     * que reinterpretarlo a uint64x2_t antes de combinarlo.
     * Los argumentos se declaran `poly64_t` (tipo opaco distinto de uint64_t
     * en el ABI de GCC). El cast explícito permite compilar la ruta PMULL
     * aunque el binario base no tenga __ARM_FEATURE_CRYPTO activo: la
     * instrucción real la habilita target("arch=armv8-a+crypto") y el
     * dispatch runtime sólo la invoca si el núcleo expone AES+SHA2. */
    uint64x2_t lo = vreinterpretq_u64_p128(vmull_p64((poly64_t)vget_low_u64(x),
                                                     (poly64_t)vget_low_u64(k)));
    uint64x2_t hi = vreinterpretq_u64_p128(vmull_p64((poly64_t)vget_high_u64(x),
                                                     (poly64_t)vget_high_u64(k)));
    return veorq_u64(veorq_u64(lo, hi), d);
}

CRT_CRYPTO_TARGET
static uint32_t crc32e_pmull_impl(uint32_t seed, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = seed;
    const uint64x2_t k = vcombine_u64(vcreate_u64(CRC32E_K16_LO),
                                      vcreate_u64(CRC32E_K16_HI));
    if (len >= 64u) {
        const uint64x2_t kL = vcombine_u64(vcreate_u64(CRC32E_K64_LO),
                                           vcreate_u64(CRC32E_K64_HI));
        __builtin_prefetch(p + 256, 0, 3);
        uint64x2_t x0 = veorq_u64(vld1q_u64((const uint64_t*)(p)),
                                  vsetq_lane_u64((uint64_t)crc, vdupq_n_u64(0), 0));
        uint64x2_t x1 = vld1q_u64((const uint64_t*)(p + 16));
        uint64x2_t x2 = vld1q_u64((const uint64_t*)(p + 32));
        uint64x2_t x3 = vld1q_u64((const uint64_t*)(p + 48));
        p += 64; len -= 64u;
        while (len >= 64u) {
            x0 = crc32e_pmull_step(x0, kL, vld1q_u64((const uint64_t*)(p)));
            x1 = crc32e_pmull_step(x1, kL, vld1q_u64((const uint64_t*)(p + 16)));
            x2 = crc32e_pmull_step(x2, kL, vld1q_u64((const uint64_t*)(p + 32)));
            x3 = crc32e_pmull_step(x3, kL, vld1q_u64((const uint64_t*)(p + 48)));
            p += 64; len -= 64u;
        }
        const uint64x2_t z = vdupq_n_u64(0);
        x0 = crc32e_pmull_step(x0, k, z);
        x0 = crc32e_pmull_step(x0, k, z);
        x0 = crc32e_pmull_step(x0, k, z);
        x1 = crc32e_pmull_step(x1, k, z);
        x1 = crc32e_pmull_step(x1, k, z);
        x2 = crc32e_pmull_step(x2, k, z);
        const uint64x2_t r = veorq_u64(veorq_u64(x0, x1), veorq_u64(x2, x3));
        uint8_t b[16]; vst1q_u8(b, vreinterpretq_u8_u64(r));
        crc = crc32e_sw16_impl(0u, b, sizeof(b));
    } else if (len >= 16u) {
        uint64x2_t x = veorq_u64(vld1q_u64((const uint64_t*)p),
                                 vsetq_lane_u64((uint64_t)crc, vdupq_n_u64(0), 0));
        p += 16; len -= 16u;
        while (len >= 16u) {
            x = crc32e_pmull_step(x, k, vld1q_u64((const uint64_t*)p));
            p += 16; len -= 16u;
        }
        uint8_t b[16]; vst1q_u8(b, vreinterpretq_u8_u64(x));
        crc = crc32e_sw16_impl(0u, b, sizeof(b));
    }
    return crc32e_sw16_impl(crc, p, len);
}

#undef CRC_HW_U64
#endif /* CRT_ARM64 */

/* ================================================================== */
/* 4-bis. RISC-V 64 (RV64): CRC por plegado con Zbc (clmul/clmulh)     */
/* ================================================================== */
/* RISC-V NO define instrucción CRC. La ruta acelerada es la multiplicación
 * sin acarreo de la extensión Zbc (clmul/clmulh), con el MISMO esquema de
 * plegado 4x128 b de x86 (PCLMULQDQ) y AArch64 (PMULL). Se emulan los 128 b
 * con dos registros de 64 b y se replica exactamente `crc_foldstep`:
 *     resultado = (x.lo (x) k.lo) ^ (x.hi (x) k.hi) ^ d
 * donde (x) es el producto carry-less de 128 b compuesto por clmul (mitad
 * baja) y clmulh (mitad alta). Verificado empíricamente que
 * `_mm_clmulepi64_si128(.,.,0x00)` == (clmul, clmulh), por lo que la ruta es
 * BIT-EXACTA con el resto de backends y con la PDU EtherTux.
 *
 * Determinismo / WCET: sin asignación dinámica ni ramas dependientes de datos;
 * por iteración del bucle principal (64 B) se ejecutan 8 clmul + 8 clmulh + 8
 * XOR, con las cuatro vías independientes (ocultan la latencia del clmul).
 *
 * Portabilidad: el backend SÓLO se compila con __riscv_zbc (ver CRT_RV_ZBC).
 * El binario base rv64gc no contiene estas instrucciones; la activación se
 * decide en la HAL tras la detección runtime. */
#if CRT_RV_ZBC
typedef struct { uint64_t lo, hi; } crt_rv_u128;

static inline uint64_t crt_rv_clmul(uint64_t a, uint64_t b) {
    uint64_t r; __asm__("clmul %0, %1, %2" : "=r"(r) : "r"(a), "r"(b)); return r;
}
static inline uint64_t crt_rv_clmulh(uint64_t a, uint64_t b) {
    uint64_t r; __asm__("clmulh %0, %1, %2" : "=r"(r) : "r"(a), "r"(b)); return r;
}
static inline crt_rv_u128 crt_rv_foldstep(crt_rv_u128 x, crt_rv_u128 k, crt_rv_u128 d) {
    crt_rv_u128 r;
    r.lo = crt_rv_clmul(x.lo, k.lo)  ^ crt_rv_clmul(x.hi, k.hi)  ^ d.lo;
    r.hi = crt_rv_clmulh(x.lo, k.lo) ^ crt_rv_clmulh(x.hi, k.hi) ^ d.hi;
    return r;
}
static inline crt_rv_u128 crt_rv_load128(const uint8_t* p) {
    crt_rv_u128 v;
    memcpy(&v.lo, p, 8);
    memcpy(&v.hi, p + 8, 8);
    return v;
}
static inline void crt_rv_store128(uint8_t b[16], crt_rv_u128 v) {
    memcpy(b, &v.lo, 8);
    memcpy(b + 8, &v.hi, 8);
}

/* Genera una implementación de plegado 4x128 B para el polinomio y la
 * función de reducción indicados. `K16_*` son las constantes de plegado de
 * 128 b y `K64_*` las de 64 B; `REDUCE_FN` reduce 16 B a un registro CRC. */
#define CRT_RV_FOLD_IMPL(NAME, K16_LO, K16_HI, K64_LO, K64_HI, REDUCE_FN)       \
static uint32_t NAME(uint32_t seed, const void* data, size_t len) {             \
    const uint8_t* p = (const uint8_t*)data;                                    \
    uint32_t crc = seed;                                                        \
    const crt_rv_u128 k = { (K16_LO), (K16_HI) };                               \
    if (len >= 64u) {                                                           \
        const crt_rv_u128 kL = { (K64_LO), (K64_HI) };                          \
        const crt_rv_u128 z  = { 0u, 0u };                                      \
        crt_rv_u128 x0 = crt_rv_load128(p);                                     \
        crt_rv_u128 x1 = crt_rv_load128(p + 16);                                \
        crt_rv_u128 x2 = crt_rv_load128(p + 32);                                \
        crt_rv_u128 x3 = crt_rv_load128(p + 48);                                \
        x0.lo ^= (uint64_t)crc;                                                 \
        p += 64u; len -= 64u;                                                   \
        while (len >= 64u) {                                                    \
            __builtin_prefetch(p + 256, 0, 3);                                  \
            x0 = crt_rv_foldstep(x0, kL, crt_rv_load128(p));                    \
            x1 = crt_rv_foldstep(x1, kL, crt_rv_load128(p + 16));               \
            x2 = crt_rv_foldstep(x2, kL, crt_rv_load128(p + 32));               \
            x3 = crt_rv_foldstep(x3, kL, crt_rv_load128(p + 48));               \
            p += 64u; len -= 64u;                                               \
        }                                                                       \
        x0 = crt_rv_foldstep(x0, k, z);                                         \
        x0 = crt_rv_foldstep(x0, k, z);                                         \
        x0 = crt_rv_foldstep(x0, k, z);                                         \
        x1 = crt_rv_foldstep(x1, k, z);                                         \
        x1 = crt_rv_foldstep(x1, k, z);                                         \
        x2 = crt_rv_foldstep(x2, k, z);                                         \
        const crt_rv_u128 r = { x0.lo ^ x1.lo ^ x2.lo ^ x3.lo,                  \
                                x0.hi ^ x1.hi ^ x2.hi ^ x3.hi };                \
        uint8_t b[16];                                                          \
        crt_rv_store128(b, r);                                                  \
        crc = (REDUCE_FN)(0u, b, sizeof(b));                                    \
    } else if (len >= 16u) {                                                    \
        crt_rv_u128 x = crt_rv_load128(p);                                      \
        x.lo ^= (uint64_t)crc;                                                  \
        p += 16u; len -= 16u;                                                   \
        while (len >= 16u) {                                                    \
            x = crt_rv_foldstep(x, k, crt_rv_load128(p));                       \
            p += 16u; len -= 16u;                                               \
        }                                                                       \
        uint8_t b[16];                                                          \
        crt_rv_store128(b, x);                                                  \
        crc = (REDUCE_FN)(0u, b, sizeof(b));                                    \
    }                                                                           \
    return (REDUCE_FN)(crc, p, len);                                            \
}

/* CRC-32C (Castagnoli) y CRC-32/IEEE 802.3 con las mismas constantes de
 * plegado que x86/ARM; la reducción reutiliza las tablas slice-by-16. */
CRT_RV_FOLD_IMPL(crc_rv_zbc_impl,    CRC32C_K16_LO, CRC32C_K16_HI,
                 CRC32C_K64_LO, CRC32C_K64_HI, crc_sw16_impl)
CRT_RV_FOLD_IMPL(crc32e_rv_zbc_impl, CRC32E_K16_LO, CRC32E_K16_HI,
                 CRC32E_K64_LO, CRC32E_K64_HI, crc32e_sw16_impl)

#undef CRT_RV_FOLD_IMPL
#endif /* CRT_RV_ZBC */

/* ================================================================== */
/* 5. GF(2^8): tablas y kernels de multiplicar-acumular                */
/* ================================================================== */

static CRT_ALIGNED(64) uint8_t s_gf_exp[512];
static CRT_ALIGNED(64) uint8_t s_gf_log[256];
static CRT_ALIGNED(64) uint8_t s_gf_mul[256][256];

static inline uint8_t gf_inv_i(uint8_t a) {
    return a ? s_gf_exp[255u - s_gf_log[a]] : 0u;
}
static inline uint8_t rs_coef(unsigned k, unsigned p, unsigned j) {
    return gf_inv_i((uint8_t)((k + p) ^ j));
}

static void gf_build_tables(void) {
    unsigned x = 1u;
    for (unsigned i = 0; i < 255u; i++) {   /* contador int: nunca uint8_t */
        s_gf_exp[i] = (uint8_t)x;
        s_gf_log[x] = (uint8_t)i;
        x <<= 1;
        if (x & 0x100u) x ^= 0x11Du;
    }
    for (unsigned i = 255u; i < 512u; i++) s_gf_exp[i] = s_gf_exp[i - 255u];
    s_gf_log[0] = 0u;
    for (unsigned a = 0; a < 256u; a++) {
        for (unsigned b = 0; b < 256u; b++) {
            s_gf_mul[a][b] = (a == 0u || b == 0u)
                ? 0u : s_gf_exp[s_gf_log[a] + s_gf_log[b]];
        }
    }
}

static void gf_muladd_scalar(uint8_t c, const uint8_t* restrict src,
                             uint8_t* restrict dst, size_t len) {
    const uint8_t* row = s_gf_mul[c];
    for (size_t i = 0; i < len; i++) dst[i] ^= row[src[i]];
}

#if CRT_X86
__attribute__((target("avx2")))
static void gf_muladd_avx2(uint8_t c, const uint8_t* restrict src,
                           uint8_t* restrict dst, size_t len) {
    uint8_t lo[16], hi[16];
    for (unsigned t = 0; t < 16u; t++) {
        lo[t] = s_gf_mul[c][t];
        hi[t] = s_gf_mul[c][t << 4];
    }
    const __m256i L = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)lo));
    const __m256i H = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)hi));
    const __m256i mask = _mm256_set1_epi8(0x0F);
    while (len >= 32u) {
        __m256i x = _mm256_loadu_si256((const __m256i*)src);
        __m256i r = _mm256_xor_si256(
            _mm256_shuffle_epi8(L, _mm256_and_si256(x, mask)),
            _mm256_shuffle_epi8(H, _mm256_and_si256(_mm256_srli_epi16(x, 4), mask)));
        __m256i d = _mm256_loadu_si256((const __m256i*)dst);
        _mm256_storeu_si256((__m256i*)dst, _mm256_xor_si256(d, r));
        src += 32; dst += 32; len -= 32u;
    }
    const uint8_t* row = s_gf_mul[c];
    for (size_t i = 0; i < len; i++) dst[i] ^= row[src[i]];
}

__attribute__((target("avx512f,avx512bw")))
static void gf_muladd_avx512(uint8_t c, const uint8_t* restrict src,
                             uint8_t* restrict dst, size_t len) {
    uint8_t lo[16], hi[16];
    for (unsigned t = 0; t < 16u; t++) {
        lo[t] = s_gf_mul[c][t];
        hi[t] = s_gf_mul[c][t << 4];
    }
    const __m512i L = _mm512_broadcast_i32x4(_mm_loadu_si128((const __m128i*)lo));
    const __m512i H = _mm512_broadcast_i32x4(_mm_loadu_si128((const __m128i*)hi));
    const __m512i mask = _mm512_set1_epi8(0x0F);
    while (len >= 64u) {
        __m512i x = _mm512_loadu_si512((const __m512i*)src);
        __m512i r = _mm512_xor_si512(
            _mm512_shuffle_epi8(L, _mm512_and_si512(x, mask)),
            _mm512_shuffle_epi8(H, _mm512_and_si512(_mm512_srli_epi16(x, 4), mask)));
        __m512i d = _mm512_loadu_si512((const __m512i*)dst);
        _mm512_storeu_si512((__m512i*)dst, _mm512_xor_si512(d, r));
        src += 64; dst += 64; len -= 64u;
    }
    const uint8_t* row = s_gf_mul[c];
    for (size_t i = 0; i < len; i++) dst[i] ^= row[src[i]];
}
#endif /* CRT_X86 */

#if CRT_ARM64
static void gf_muladd_neon(uint8_t c, const uint8_t* restrict src,
                           uint8_t* restrict dst, size_t len) {
    uint8_t lo[16], hi[16];
    for (unsigned t = 0; t < 16u; t++) {
        lo[t] = s_gf_mul[c][t];
        hi[t] = s_gf_mul[c][t << 4];
    }
    const uint8x16_t L = vld1q_u8(lo), H = vld1q_u8(hi);
    const uint8x16_t mask = vdupq_n_u8(0x0F);
    while (len >= 32u) {
        uint8x16_t x0 = vld1q_u8(src), x1 = vld1q_u8(src + 16);
        uint8x16_t r0 = veorq_u8(vqtbl1q_u8(L, vandq_u8(x0, mask)),
                                 vqtbl1q_u8(H, vshrq_n_u8(x0, 4)));
        uint8x16_t r1 = veorq_u8(vqtbl1q_u8(L, vandq_u8(x1, mask)),
                                 vqtbl1q_u8(H, vshrq_n_u8(x1, 4)));
        vst1q_u8(dst,      veorq_u8(vld1q_u8(dst),      r0));
        vst1q_u8(dst + 16, veorq_u8(vld1q_u8(dst + 16), r1));
        src += 32; dst += 32; len -= 32u;
    }
    while (len >= 16u) {
        uint8x16_t x = vld1q_u8(src);
        uint8x16_t r = veorq_u8(vqtbl1q_u8(L, vandq_u8(x, mask)),
                                vqtbl1q_u8(H, vshrq_n_u8(x, 4)));
        vst1q_u8(dst, veorq_u8(vld1q_u8(dst), r));
        src += 16; dst += 16; len -= 16u;
    }
    const uint8_t* row = s_gf_mul[c];
    for (size_t i = 0; i < len; i++) dst[i] ^= row[src[i]];
}
#elif CRT_ARM32
/* Cortex-A7: NEON de 64 bits. vtbl2 indexa una tabla de 16 bytes. */
static void gf_muladd_neon(uint8_t c, const uint8_t* restrict src,
                           uint8_t* restrict dst, size_t len) {
    uint8_t lo[16], hi[16];
    for (unsigned t = 0; t < 16u; t++) {
        lo[t] = s_gf_mul[c][t];
        hi[t] = s_gf_mul[c][t << 4];
    }
    uint8x8x2_t L, H;
    L.val[0] = vld1_u8(lo);      L.val[1] = vld1_u8(lo + 8);
    H.val[0] = vld1_u8(hi);      H.val[1] = vld1_u8(hi + 8);
    const uint8x8_t mask = vdup_n_u8(0x0F);
    while (len >= 16u) {
        uint8x8_t x0 = vld1_u8(src), x1 = vld1_u8(src + 8);
        uint8x8_t r0 = veor_u8(vtbl2_u8(L, vand_u8(x0, mask)),
                               vtbl2_u8(H, vshr_n_u8(x0, 4)));
        uint8x8_t r1 = veor_u8(vtbl2_u8(L, vand_u8(x1, mask)),
                               vtbl2_u8(H, vshr_n_u8(x1, 4)));
        vst1_u8(dst,     veor_u8(vld1_u8(dst),     r0));
        vst1_u8(dst + 8, veor_u8(vld1_u8(dst + 8), r1));
        src += 16; dst += 16; len -= 16u;
    }
    while (len >= 8u) {
        uint8x8_t x = vld1_u8(src);
        uint8x8_t r = veor_u8(vtbl2_u8(L, vand_u8(x, mask)),
                              vtbl2_u8(H, vshr_n_u8(x, 4)));
        vst1_u8(dst, veor_u8(vld1_u8(dst), r));
        src += 8; dst += 8; len -= 8u;
    }
    const uint8_t* row = s_gf_mul[c];
    for (size_t i = 0; i < len; i++) dst[i] ^= row[src[i]];
}
#endif

static bool gf_kernel_verify(gf_muladd_fn fn) {
    static const size_t lens[] = { 257u, 65u, 13u };
    uint8_t src[257], d1[257], d2[257];
    uint32_t x = 0x243F6A88u;
    for (size_t i = 0; i < sizeof(src); i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        src[i] = (uint8_t)x;
    }
    for (unsigned c = 0; c < 256u; c++) {
        for (size_t l = 0; l < sizeof(lens) / sizeof(lens[0]); l++) {
            memset(d1, 0xA5, sizeof(d1));
            memset(d2, 0xA5, sizeof(d2));
            gf_muladd_scalar((uint8_t)c, src, d1, lens[l]);
            fn((uint8_t)c, src, d2, lens[l]);
            if (memcmp(d1, d2, lens[l]) != 0) return false;
        }
    }
    return true;
}

static inline void gf_muladd_k(gf_muladd_fn fn, uint8_t c,
                               const uint8_t* src, uint8_t* dst, size_t len) {
    if (c == 0u || len == 0u) return;
    if (CRT_UNLIKELY(src == dst)) {
        const uint8_t cc = (uint8_t)(c ^ 1u);
        if (cc == 0u) return;
        const uint8_t* row = s_gf_mul[cc];
        for (size_t i = 0; i < len; i++) dst[i] = row[dst[i]];
        return;
    }
    if (c == 1u) {
        for (size_t i = 0; i < len; i++) dst[i] ^= src[i];
        return;
    }
    fn(c, src, dst, len);
}

static inline void gf_muladd(uint8_t c, const uint8_t* src, uint8_t* dst, size_t len) {
    gf_muladd_k(atomic_load_explicit(&s_gf_fn, memory_order_relaxed), c, src, dst, len);
}

API uint8_t gf8_mul(uint8_t a, uint8_t b) {
    ensure_init();
    return s_gf_mul[a][b];
}

API uint8_t gf8_inv(uint8_t a) {
    ensure_init();
    return gf_inv_i(a);
}

/* ================================================================== */
/* 6. Detección de CPU                                                 */
/* ================================================================== */

#if CRT_X86
static uint64_t xgetbv0(void) {
    unsigned lo = 0u, hi = 0u;
    __asm__ __volatile__(".byte 0x0f, 0x01, 0xd0" : "=a"(lo), "=d"(hi) : "c"(0u));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static void cpu_detect_x86(hw_caps_t* c) {
    unsigned eax, ebx, ecx, edx;
    const unsigned max_leaf = __get_cpuid_max(0, NULL);
    const unsigned max_ext  = __get_cpuid_max(0x80000000u, NULL);

    if (max_leaf >= 1u) {
        __cpuid(0, eax, ebx, ecx, edx);
        memcpy(c->cpu_vendor + 0, &ebx, 4);
        memcpy(c->cpu_vendor + 4, &edx, 4);
        memcpy(c->cpu_vendor + 8, &ecx, 4);
        c->cpu_vendor[12] = '\0';

        __cpuid(1, eax, ebx, ecx, edx);
        const unsigned bf = (eax >> 8) & 0xFu, bm = (eax >> 4) & 0xFu;
        const unsigned ef = (eax >> 20) & 0xFFu, em = (eax >> 16) & 0xFu;
        c->cpu_stepping = eax & 0xFu;
        c->cpu_family   = (bf == 0xFu) ? (bf + ef) : bf;
        c->cpu_model    = (bf == 0x6u || bf == 0xFu) ? ((em << 4) | bm) : bm;

        c->isa_sse42  = ((ecx >> 20) & 1u) != 0u;
        c->isa_pclmul = ((ecx >>  1) & 1u) != 0u;
        c->isa_aes    = ((ecx >> 25) & 1u) != 0u;

        const bool osxsave = ((ecx >> 27) & 1u) != 0u;
        const bool avx_cpu = ((ecx >> 28) & 1u) != 0u;
        const uint64_t xcr0 = osxsave ? xgetbv0() : 0u;
        const bool ymm = osxsave && ((xcr0 & 0x06u) == 0x06u);
        const bool zmm = osxsave && ((xcr0 & 0xE6u) == 0xE6u);
        c->isa_avx = avx_cpu && ymm;

        if (max_leaf >= 7u) {
            __cpuid_count(7, 0, eax, ebx, ecx, edx);
            c->isa_bmi2     = ((ebx >>  8) & 1u) != 0u;
            c->isa_adx      = ((ebx >> 19) & 1u) != 0u;
            c->isa_sha      = ((ebx >> 29) & 1u) != 0u;
            c->isa_avx2     = ((ebx >>  5) & 1u) != 0u && c->isa_avx;
            const bool f    = ((ebx >> 16) & 1u) != 0u && zmm;
            c->isa_avx512f  = f;
            c->isa_avx512dq = ((ebx >> 17) & 1u) != 0u && f;
            c->isa_avx512bw = ((ebx >> 30) & 1u) != 0u && f;
            c->isa_avx512vl = ((ebx >> 31) & 1u) != 0u && f;
            c->isa_gfni     = ((ecx >>  8) & 1u) != 0u;
            c->isa_vaes     = ((ecx >>  9) & 1u) != 0u && ymm;
            c->isa_vpclmul  = ((ecx >> 10) & 1u) != 0u && ymm;
        }
    }

    if (max_ext >= 0x80000004u) {
        for (unsigned i = 0; i < 3u; i++) {
            __cpuid(0x80000002u + i, eax, ebx, ecx, edx);
            memcpy(c->cpu_brand + i * 16u + 0u,  &eax, 4);
            memcpy(c->cpu_brand + i * 16u + 4u,  &ebx, 4);
            memcpy(c->cpu_brand + i * 16u + 8u,  &ecx, 4);
            memcpy(c->cpu_brand + i * 16u + 12u, &edx, 4);
        }
        c->cpu_brand[48] = '\0';
        size_t lead = 0u;
        while (c->cpu_brand[lead] == ' ') lead++;
        if (lead > 0u) {
            memmove(c->cpu_brand, c->cpu_brand + lead, strlen(c->cpu_brand + lead) + 1u);
        }
    }
}
#endif /* CRT_X86 */

#if CRT_ARM64 || CRT_ARM32
static bool s_arm_crc;

#if TUX_PLATFORM_APPLE
/* Darwin no expone getauxval()/AT_HWCAP. El equivalente fiable es el sysctl.
 * Devuelve false si la clave no existe (SO antiguo sin esa extensión). */
static bool apple_sysctl_bool(const char* name) {
    int32_t v = 0;
    size_t n = sizeof(v);
    if (sysctlbyname(name, &v, &n, NULL, 0) != 0) {
        return false;
    }
    return v != 0;
}
#endif

static void cpu_detect_arm(hw_caps_t* c) {
#if TUX_PLATFORM_APPLE
    /* Darwin/AArch64: capacidades desde el sysctl.
     *   hw.optional.armv8_crc32     → extensión CRC32 (ARMv8.1)
     *   hw.optional.arm.FEAT_AES    → AES  (crypto ARMv8)
     *   hw.optional.arm.FEAT_SHA256 → SHA2 (crypto ARMv8)
     * Fase de init: no afecta al WCET del camino caliente. */
    s_arm_crc       = apple_sysctl_bool("hw.optional.armv8_crc32");
    c->isa_aes      = apple_sysctl_bool("hw.optional.arm.FEAT_AES");
    c->isa_sha      = apple_sysctl_bool("hw.optional.arm.FEAT_SHA256");
    c->armv8_crypto = c->isa_aes && c->isa_sha;
    snprintf(c->cpu_vendor, sizeof(c->cpu_vendor), "Apple");
#if !TUXWARP_HWACCEL_MINIMAL
    {   /* Identidad: nombre comercial del SoC (p. ej. "Apple M1"). */
        char brand[64];
        size_t n = sizeof(brand);
        if (sysctlbyname("machdep.cpu.brand_string", brand, &n, NULL, 0) == 0) {
            brand[sizeof(brand) - 1u] = '\0';
            snprintf(c->cpu_brand, sizeof(c->cpu_brand), "%s", brand);
        }
    }
#endif
#else  /* !TUX_PLATFORM_APPLE — Linux */
    const unsigned long h = getauxval(AT_HWCAP);
#if CRT_ARM64
    s_arm_crc  = (h & HWCAP_CRC32) != 0ul;
    c->isa_aes = (h & HWCAP_AES)   != 0ul;
    c->isa_sha = (h & HWCAP_SHA2)  != 0ul;
    /* FIX: campo del struct nunca se rellenaba antes. "Extensiones AES/SHA
     * de ARMv8" implica AMBAS presentes. */
    c->armv8_crypto = c->isa_aes && c->isa_sha;
#else
    s_arm_crc  = false;
    c->isa_aes = false;
    c->isa_sha = false;
    c->armv8_crypto = false;
#endif
    snprintf(c->cpu_vendor, sizeof(c->cpu_vendor), "ARM");
#endif /* TUX_PLATFORM_APPLE */

#if CRT_ARM64 && defined(__linux__)
#if !TUXWARP_HWACCEL_MINIMAL
    FILE* f = fopen("/sys/devices/system/cpu/cpu0/regs/identification/midr_el1", "r");
    if (f != NULL) {
        unsigned long long midr = 0ull;
        if (fscanf(f, "%llx", &midr) == 1) {
            const unsigned impl = (unsigned)((midr >> 24) & 0xFFu);
            const unsigned part = (unsigned)((midr >>  4) & 0xFFFu);
            const unsigned rev  = (unsigned)( midr        & 0xFu);
            c->cpu_family = impl; c->cpu_model = part; c->cpu_stepping = rev;
            const char* v = "ARM";
            switch (impl) {
                case 0x42: v = "Broadcom";  break;
                case 0x43: v = "Cavium";    break;
                case 0x46: v = "Fujitsu";   break;
                case 0x48: v = "HiSilicon"; break;
                case 0x4E: v = "NVIDIA";    break;
                case 0x50: v = "APM";       break;
                case 0x51: v = "Qualcomm";  break;
                case 0x53: v = "Samsung";   break;
                case 0x56: v = "Marvell";   break;
                case 0x61: v = "Apple";     break;
                case 0x69: v = "Intel";     break;
                case 0xC0: v = "Ampere";    break;
                default:   v = "ARM";       break;
            }
            snprintf(c->cpu_vendor, sizeof(c->cpu_vendor), "%s", v);
            snprintf(c->cpu_brand, sizeof(c->cpu_brand),
                     "ARMv8-A (part 0x%03x r%u)", part, rev);
        }
        fclose(f);
    }
#endif /* !TUXWARP_HWACCEL_MINIMAL */
#elif CRT_ARM32 && defined(__linux__)
#if !TUXWARP_HWACCEL_MINIMAL
    FILE* f = fopen("/proc/cpuinfo", "r");
    if (f != NULL) {
        char line[256];
        for (int i = 0; i < 64 && fgets(line, sizeof(line), f) != NULL; i++) {
            const char* v = NULL;
            if (strncmp(line, "Hardware", 8) == 0)      v = strchr(line, ':');
            else if (strncmp(line, "Processor", 9) == 0) v = strchr(line, ':');
            if (v != NULL) {
                v++;
                while (*v == ' ') v++;
                size_t n = strcspn(v, "\r\n");
                if (n >= sizeof(c->cpu_brand)) n = sizeof(c->cpu_brand) - 1u;
                memcpy(c->cpu_brand, v, n);
                c->cpu_brand[n] = '\0';
            }
        }
        fclose(f);
    }
#endif /* !TUXWARP_HWACCEL_MINIMAL */
#endif
}
#endif /* ARM */

#if CRT_RV64
#if !TUXWARP_HWACCEL_MINIMAL
/* Analiza la cadena `isa` de /proc/cpuinfo (p. ej.
 * "rv64imafdcv_zicsr_zba_zbb_zbc_zsb_zbkb_...") marcando la letra vectorial
 * 'v' (en el prefijo de versión rv64<letras>) y los tokens exactos
 * zbc/zbkb/zvbc. Sin memoria dinámica y sin leer fuera del token. */
static void crt_riscv_scan_isa(const char* s, hw_caps_t* c) {
    while (*s != '\0' && *s != '\n' && *s != '\r') {
        const char* start = s;
        while ((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9')) s++;
        const size_t n = (size_t)(s - start);
        if (n == 3u && start[0] == 'z' && start[1] == 'b' && start[2] == 'c') {
            c->isa_rv_zbc = true;
        } else if (n == 4u && strncmp(start, "zbkb", 4) == 0) {
            c->isa_rv_zbkb = true;
        } else if (n == 4u && strncmp(start, "zvbc", 4) == 0) {
            c->isa_rv_zvbc = true;
        } else if (n >= 4u && start[0] == 'r' && start[1] == 'v' &&
                   start[2] == '6' && start[3] == '4') {
            for (size_t i = 4u; i < n; i++) {
                if (start[i] == 'v') { c->isa_rv_vector = true; break; }
            }
        }
        if (*s == '_') { s++; continue; }
        break;
    }
}
#endif /* !TUXWARP_HWACCEL_MINIMAL */

/* RISC-V 64: no hay instrucción CRC; las rutas aceleradas usan la
 * multiplicación sin acarreo Zbc. Se consulta primero `riscv_hwprobe` (Linux
 * 6.4+, vía autoritativa) y, si no está disponible, el campo `isa` de
 * /proc/cpuinfo. AT_HWCAP sólo refleja las letras base (I/M/A/F/D/C/V) y NO
 * cubre Zbc/Zbkb/Zvbc. Fase de init: no afecta al WCET del camino caliente. */
static void cpu_detect_riscv(hw_caps_t* c) {
    snprintf(c->cpu_vendor, sizeof(c->cpu_vendor), "RISC-V");
#if defined(__linux__) && defined(__NR_riscv_hwprobe) && defined(__has_include)
#if __has_include(<asm/hwprobe.h>)
    {
        struct riscv_hwprobe pairs[1];
        pairs[0].key   = RISCV_HWPROBE_KEY_IMA_EXT_0;
        pairs[0].value = 0;
        if (syscall(__NR_riscv_hwprobe, pairs, 1, 0, NULL, 0) == 0) {
            const unsigned long long v = (unsigned long long)pairs[0].value;
#if defined(RISCV_HWPROBE_IMA_V)
            c->isa_rv_vector = (v & (unsigned long long)RISCV_HWPROBE_IMA_V) != 0ull;
#endif
#if defined(RISCV_HWPROBE_IMA_ZBC)
            c->isa_rv_zbc    = (v & (unsigned long long)RISCV_HWPROBE_IMA_ZBC) != 0ull;
#endif
#if defined(RISCV_HWPROBE_IMA_ZBKB)
            c->isa_rv_zbkb   = (v & (unsigned long long)RISCV_HWPROBE_IMA_ZBKB) != 0ull;
#endif
#if defined(RISCV_HWPROBE_IMA_ZVBC)
            c->isa_rv_zvbc   = (v & (unsigned long long)RISCV_HWPROBE_IMA_ZVBC) != 0ull;
#endif
        }
    }
#endif
#endif
#if !TUXWARP_HWACCEL_MINIMAL
    /* Respaldo (kernel < 6.4 o ABI sin hwprobe): /proc/cpuinfo `isa`. */
    FILE* f = fopen("/proc/cpuinfo", "r");
    if (f != NULL) {
        char line[512];
        for (int i = 0; i < 64 && fgets(line, sizeof(line), f) != NULL; i++) {
            if (strncmp(line, "isa", 3) != 0) continue;
            const char* colon = strchr(line, ':');
            if (colon == NULL) continue;
            const char* s = colon + 1;
            while (*s == ' ' || *s == '\t') s++;
            crt_riscv_scan_isa(s, c);
            break;
        }
        fclose(f);
    }
#endif /* !TUXWARP_HWACCEL_MINIMAL */
}
#endif /* CRT_RV64 */

/* ================================================================== */
/* 7. Registro de backends, verificación y arranque                    */
/* ================================================================== */

typedef struct {
    const char* name;
    crc_raw_fn  fn;
    bool        available;
} crc_backend_entry_t;

static crc_backend_entry_t s_crc_backends[] = {
    { "slice-by-8", crc_ref_raw,    true  },
    { "sw16",       crc_sw16_impl,  false },
#if CRT_X86
    { "avx2-sw16",  crc_avx2_impl,  false },
    { "sse4.2-x4",  crc_sse42_impl, false },
    { "pclmul",     crc_pclmul_impl, false },
    { "vpclmulqdq", crc_vpclmul_impl, false },
#endif
#if CRT_NEON
    { "neon-sw16",  crc_neon_impl,  false },
#endif
#if CRT_ARM64
    { "armv8-crc",  crc_armv8_impl, false },
#endif
#if CRT_RV_ZBC
    { "rv-zbc",     crc_rv_zbc_impl, false },
#endif
};

static crc_backend_entry_t* crc_backend_find(const char* name) {
    const size_t n = sizeof(s_crc_backends) / sizeof(s_crc_backends[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(s_crc_backends[i].name, name) == 0) return &s_crc_backends[i];
    }
    return NULL;
}

static bool crc_backend_verify(crc_raw_fn fn) {
    static const size_t lens[] = {
        0u, 1u, 3u, 7u, 8u, 15u, 16u, 31u, 32u, 48u, 60u, 63u, 64u, 65u,
        127u, 128u, 192u, 255u, 256u, 257u, 320u, 511u, 512u, 1023u, 1024u,
        1025u, 1280u, 1500u, 2048u, 2049u, 3072u, 4096u
    };
    static const uint32_t seeds[] = { 0u, 0xFFFFFFFFu, 0x12345678u, 0xA5A5A5A5u };
    static CRT_ALIGNED(64) uint8_t buf[4096];
    uint32_t x = 0x9E3779B9u;
    for (size_t i = 0; i < sizeof(buf); i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        buf[i] = (uint8_t)x;
    }
    for (size_t i = 0; i < sizeof(lens) / sizeof(lens[0]); i++) {
        for (size_t s = 0; s < sizeof(seeds) / sizeof(seeds[0]); s++) {
            if (fn(seeds[s], buf, lens[i]) != crc_ref_raw(seeds[s], buf, lens[i])) {
                return false;
            }
        }
    }
    return true;
}

static void crc_activate(const char* name, crc_raw_fn fn) {
    s_caps.crc32c_backend = name;
    s_caps.crc32c_hw = (strcmp(name, "slice-by-8") != 0);
    atomic_store_explicit(&s_crc_name, name, memory_order_release);
    atomic_store_explicit(&s_crc_fn, fn, memory_order_release);
}

/* Verifica un candidato contra la referencia EN ESTA CPU y lo marca
 * disponible. NO lo activa: la activación la decide crc_select_fastest()
 * tras medir el coste real de cada ruta. */
static void crc_verify_candidate(const char* name, crc_raw_fn fn) {
    crc_backend_entry_t* e = crc_backend_find(name);
    if (e == NULL) return;
    e->available = false;
    if (crc_backend_verify(fn)) {
        e->available = true;
    }
}

/* Sumidero volátil: impide que el compilador elimine el bucle de medida. */
static volatile uint32_t s_crc_probe_sink;

/* --- Selección del backend CRC-32C más rápido (fase única de init) ---
 * Activar "el último que verifica" no refleja el rendimiento real: en x86-64
 * el CRC-32C por instrucción (SSE4.2) supera al slicing AVX2 por software, y
 * en AArch64 el CRC por instrucción (ARMv8) supera al NEON. Por eso se mide
 * cada ruta disponible sobre la MTU de EtherTux (1504 B) y se activa la más
 * barata. Bucles acotados y coste one-shot (~5 rondas x 1024 iteraciones por
 * backend: la medición debe ser lo bastante larga para fijar la frecuencia
 * del núcleo; con series cortas los backends medidos más tarde parecían más
 * rápidos por la rampa y se elegía una ruta subóptima). No altera el
 * resultado (todas las rutas verifican el CRC idéntico), la ABI ni el
 * determinismo del protocolo: sólo elige la ruta. */
#define CRC_SELECT_LEN    1504u
#define CRC_SELECT_ROUNDS 5u
#define CRC_SELECT_ITERS  1024u

static uint64_t crc_backend_cost_ns(crc_raw_fn fn) {
    static CRT_ALIGNED(64) uint8_t buf[CRC_SELECT_LEN];
    for (size_t i = 0; i < sizeof(buf); i++) {
        buf[i] = (uint8_t)(i * 31u + 7u);
    }
    uint32_t acc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < CRC_SELECT_ITERS; i++) {          /* calentamiento */
        acc = fn(acc, buf, sizeof(buf));
    }
    uint64_t best = UINT64_MAX;
    for (uint32_t r = 0; r < CRC_SELECT_ROUNDS; r++) {
        struct timespec t0, t1;
        (void)clock_gettime(CLOCK_MONOTONIC, &t0);
        for (uint32_t i = 0; i < CRC_SELECT_ITERS; i++) {
            acc = fn(acc, buf, sizeof(buf));
        }
        (void)clock_gettime(CLOCK_MONOTONIC, &t1);
        const uint64_t dt = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ull
                          + (uint64_t)(t1.tv_nsec - t0.tv_nsec);
        if (dt < best) best = dt;
    }
    if (acc == 0xDEADBEEFu) s_crc_probe_sink = acc;
    return best;
}

static void crc_select_fastest(void) {
    const size_t n = sizeof(s_crc_backends) / sizeof(s_crc_backends[0]);
    crc_raw_fn  best_fn   = crc_ref_raw;
    const char* best_name = "slice-by-8";
    uint64_t    best_cost = UINT64_MAX;
    for (size_t i = 0; i < n; i++) {
        crc_backend_entry_t* e = &s_crc_backends[i];
        if (!e->available) continue;
        const uint64_t cost = crc_backend_cost_ns(e->fn);
        if (cost < best_cost) {
            best_cost = cost;
            best_fn   = e->fn;
            best_name = e->name;
        }
    }
    crc_activate(best_name, best_fn);
}

/* --- Registro y selección de backends CRC-32/IEEE 802.3 (CRC de la PDU) ---
 * Infraestructura INDEPENDIENTE de la del CRC-32C: el CRC de la PDU EtherTux
 * es ahora el IEEE y conmuta su propia ruta sin tocar `s_crc_backends[]`.
 * Mismas garantías: toda ruta se verifica BIT-EXACTA contra crc32e_ref_raw()
 * (32 longitudes × 4 semillas) en ESTA CPU antes de medirse y activarse; si
 * falla, se descarta permanentemente y queda la referencia como suelo. La
 * medición elige la ruta más barata sobre la MTU de EtherTux (1504 B). */
static crc_backend_entry_t s_c32e_backends[] = {
    { "slice-by-8", crc32e_ref_raw,     true  },
    { "sw16",       crc32e_sw16_impl,   false },
#if CRT_X86
    { "avx2-sw16",  crc32e_avx2_impl,   false },
    { "pclmul",     crc32e_pclmul_impl, false },
    { "vpclmul",    crc32e_vpclmul_impl, false },
#endif
#if CRT_NEON
    { "neon-sw16",  crc32e_neon_impl,   false },
#endif
#if CRT_ARM64
    { "armv8-crc",  crc32e_armv8_impl,  false },
    { "pmull",      crc32e_pmull_impl,  false },
#endif
#if CRT_RV_ZBC
    { "rv-zbc",     crc32e_rv_zbc_impl, false },
#endif
};

static crc_backend_entry_t* crc32e_backend_find(const char* name) {
    const size_t n = sizeof(s_c32e_backends) / sizeof(s_c32e_backends[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(s_c32e_backends[i].name, name) == 0) return &s_c32e_backends[i];
    }
    return NULL;
}

/* Verifica un backend CRC-32/IEEE contra la referencia SW en ESTA CPU. */
static bool crc32e_backend_verify(crc_raw_fn fn) {
    static const size_t lens[] = {
        0u, 1u, 3u, 7u, 8u, 15u, 16u, 31u, 32u, 48u, 60u, 63u, 64u, 65u,
        127u, 128u, 192u, 255u, 256u, 257u, 320u, 511u, 512u, 1023u, 1024u,
        1025u, 1280u, 1500u, 2048u, 2049u, 3072u, 4096u
    };
    static const uint32_t seeds[] = { 0u, 0xFFFFFFFFu, 0x12345678u, 0xA5A5A5A5u };
    static CRT_ALIGNED(64) uint8_t buf[4096];
    uint32_t x = 0x9E3779B9u;
    for (size_t i = 0; i < sizeof(buf); i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        buf[i] = (uint8_t)x;
    }
    for (size_t i = 0; i < sizeof(lens) / sizeof(lens[0]); i++) {
        for (size_t s = 0; s < sizeof(seeds) / sizeof(seeds[0]); s++) {
            if (fn(seeds[s], buf, lens[i]) != crc32e_ref_raw(seeds[s], buf, lens[i])) {
                return false;
            }
        }
    }
    return true;
}

/* Activa UNA sola ruta (sin crossover). La usan crc32_force_backend() y la
 * degradación de crc32_selftest(): fuerzan el backend con independencia de la
 * longitud, de modo que el resultado siga siendo bit-exacto y reproducible. */
static void crc32e_activate(const char* name, crc_raw_fn fn) {
    s_caps.crc32_backend = name;
    s_caps.crc32_hw = (strcmp(name, "slice-by-8") != 0);
    atomic_store_explicit(&s_c32e_small_name, name, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_small_fn, fn, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_mid_name, name, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_mid_fn, fn, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_crossover, (size_t)0, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_crossover2, (size_t)0, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_name, name, memory_order_release);
    atomic_store_explicit(&s_c32e_fn, fn, memory_order_release);
}

/* Publica el despacho por longitud con hasta tres bandas. Semántica:
 *   len <  t1            -> small_fn   (t1 == 0 -> sin banda corta)
 *   t1 <= len < t2       -> mid_fn     (t2 == 0 -> sin banda media)
 *   len >= t2 (o t1==t2==0) -> large_fn (también centinela s_c32e_fn)
 * `t1 == 0 y t2 == 0` desactiva el despacho (una única ruta, la grande).
 * Orden de publicación: todos los campos relajados ANTES de s_c32e_fn, que es
 * el centinela leído con acquire en crc32_raw(). Así, todo lector que observe
 * s_c32e_fn no NULL tiene garantizado ver el resto del estado (release/acquire). */
static void crc32e_publish(const char* large_name, crc_raw_fn large_fn,
                           const char* mid_name,   crc_raw_fn mid_fn,
                           const char* small_name, crc_raw_fn small_fn,
                           size_t t1, size_t t2) {
    s_caps.crc32_backend = large_name;
    s_caps.crc32_hw = (strcmp(large_name, "slice-by-8") != 0);
    atomic_store_explicit(&s_c32e_small_name, small_name, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_small_fn, small_fn, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_mid_name, mid_name, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_mid_fn, mid_fn, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_crossover, t1, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_crossover2, t2, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_name, large_name, memory_order_release);
    atomic_store_explicit(&s_c32e_fn, large_fn, memory_order_release);
}

static void crc32e_verify_candidate(const char* name, crc_raw_fn fn) {
    crc_backend_entry_t* e = crc32e_backend_find(name);
    if (e == NULL) return;
    e->available = false;
    if (crc32e_backend_verify(fn)) {
        e->available = true;
    }
}

/* Coste (ns) de un backend sobre `len` bytes, con `iters` iteraciones por
 * ronda y `rounds` rondas (se devuelve la mejor). `len` se acota a la MTU
 * EtherTux. Búfer estático: 0 asignaciones dinámicas. Fase única de init. */
static uint64_t crc32e_cost_len_ns(crc_raw_fn fn, size_t len,
                                   uint32_t iters, uint32_t rounds) {
    static CRT_ALIGNED(64) uint8_t buf[CRC_SELECT_LEN];
    if (len > sizeof(buf)) len = sizeof(buf);
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(i * 31u + 7u);
    }
    uint32_t acc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < iters; i++) {                  /* calentamiento */
        acc = fn(acc, buf, len);
    }
    uint64_t best = UINT64_MAX;
    for (uint32_t r = 0; r < rounds; r++) {
        struct timespec t0, t1;
        (void)clock_gettime(CLOCK_MONOTONIC, &t0);
        for (uint32_t i = 0; i < iters; i++) {
            acc = fn(acc, buf, len);
        }
        (void)clock_gettime(CLOCK_MONOTONIC, &t1);
        const uint64_t dt = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ull
                          + (uint64_t)(t1.tv_nsec - t0.tv_nsec);
        if (dt < best) best = dt;
    }
    if (acc == 0xDEADBEEFu) s_crc_probe_sink = acc;
    return best;
}

/* --- Despacho medido por longitud (CRC de la PDU EtherTux) ---
 * La cabecera EtherTux (26 B) y las tramas cortas son más baratas con SWAR
 * (slice-by-8 / slice-by-16 / AVX2) que con el plegado carry-less (PCLMULQDQ),
 * cuyo prólogo/epílogo no se amortiza hasta ~128 B. Se miden TRES regímenes
 * ancla (cabecera 26 B, TRAMA MÍNIMA 60 B, MTU 1504 B) y, en cada uno, se
 * conserva la ruta más barata. Después se fijan los dos umbrales donde la ruta
 * de la banda superior bate a la inferior por un MARGEN (`CRC_CROSS_MARGIN` %)
 * y CONFIRMADO en el punto SIGUIENTE de la rejilla, para no desplazar el cruce
 * por un único resultado ruidoso. El ancla media se fija en la TRAMA MÍNIMA y
 * NO en una "carga media" intermedia (p. ej. 96 B): las rutas SWAR de 16 B
 * (AVX2 slice-by-16, sw16) terminan en un bucle byte-a-byte de cola, de modo
 * que sólo brillan en múltiplos EXACTOS de 16 y DEGRADAN los desplazamientos
 * reales de trama (60 = 16x3+12, 552 = 16x34+8). Si el ancla media se midiera
 * en 96 B (múltiplo de 16) la banda media elegiría una de esas rutas y
 * perjudicaría la trama mínima (~28 % en x86-64). Con el ancla en la trama
 * mínima, cuando la SWAR ancha NO gana ahí la banda media se PLIEGA sobre la
 * corta y queda el despacho óptimo de dos bandas (corta SWAR + larga PCLMUL)
 * con el cruce por encima de la trama mínima. El resultado es bit-exacto en
 * cualquier ruta: sólo cambia CUÁL se elige. Bucle acotado, búfer estático,
 * fase única de init. */
#define CRC_SMALL_LEN    26u     /* cabecera EtherTux en el cable */
#define CRC_MID_LEN      60u     /* trama mínima EtherTux (P0) en el cable */
#define CRC_CROSS_ITERS  1024u
#define CRC_CROSS_ROUNDS 5u
#define CRC_CROSS_MARGIN 5u      /* ventaja mínima (%) para mover un umbral */

static const size_t s_crc_cross_lens[] = {
    16u, 26u, 32u, 48u, 60u, 64u, 96u, 128u, 192u, 256u, 512u, 1024u, 1504u
};

/* Menor longitud de la rejilla, ESTRICTAMENTE MAYOR que `min_len`, donde
 * `hi_fn` bate a `lo_fn` por >= `CRC_CROSS_MARGIN` por ciento CONFIRMADO en el
 * punto siguiente de la rejilla. Devuelve 0 si la ruta superior nunca llega a
 * ser claramente más barata (no hay banda). La cota `min_len` es el ancla que
 * justificó la banda inferior: el umbral no puede caer en o por debajo de ella
 * (si la ruta inferior gana en su propio ancla, la superior no puede "cruzar"
 * antes de ese punto). Sin esta cota, un backend de bloque de 16 B que sólo
 * destaca en múltiplos EXACTOS de 16 (p. ej. PCLMUL en 32/48 B, sin cola) fijaría
 * el cruce en 32 B y enviaría la trama mínima (60 B, con cola de 12 B) a una
 * ruta peor. Coste acotado: <= 2 mediciones por punto de la rejilla. */
static size_t crc32e_find_cross(crc_raw_fn lo_fn, crc_raw_fn hi_fn, size_t min_len) {
    const size_t nl = sizeof(s_crc_cross_lens) / sizeof(s_crc_cross_lens[0]);
    for (size_t k = 0; k < nl; k++) {
        const size_t L = s_crc_cross_lens[k];
        if (L <= min_len) continue;                                 /* no contradice el ancla */
        const uint64_t cl = crc32e_cost_len_ns(lo_fn, L, CRC_CROSS_ITERS, CRC_CROSS_ROUNDS);
        const uint64_t ch = crc32e_cost_len_ns(hi_fn, L, CRC_CROSS_ITERS, CRC_CROSS_ROUNDS);
        if (ch * 100u > cl * (100u - CRC_CROSS_MARGIN)) continue;   /* aún no rinde claramente mejor */
        if (k + 1u < nl) {
            const size_t L2 = s_crc_cross_lens[k + 1u];
            const uint64_t cl2 = crc32e_cost_len_ns(lo_fn, L2, CRC_CROSS_ITERS, CRC_CROSS_ROUNDS);
            const uint64_t ch2 = crc32e_cost_len_ns(hi_fn, L2, CRC_CROSS_ITERS, CRC_CROSS_ROUNDS);
            if (ch2 * 100u > cl2 * (100u - CRC_CROSS_MARGIN)) continue; /* ruido: no mueve el umbral */
        }
        return L;
    }
    return 0u;
}

static void crc32e_select_fastest(void) {
    const size_t n = sizeof(s_c32e_backends) / sizeof(s_c32e_backends[0]);

    /* Ruta más barata en cada régimen ancla (corta / media / grande). Se
     * recorre en orden de registro y SÓLO se reemplaza la mejor si otra la
     * bate por >= CRC_CROSS_MARGIN % (histéresis). Así, en una banda donde dos
     * rutas casi empatan (p. ej. AVX2 slice-by-16 vs PCLMUL en 96 B, ~4 %),
     * conserva SIEMPRE la primera del orden => elección DETERMINISTA entre
     * arranques, sin que el ruido de medición cambie la ruta de la banda. */
    crc_raw_fn  small_fn = crc32e_ref_raw; const char* small_name = "slice-by-8";
    crc_raw_fn  mid_fn   = crc32e_ref_raw; const char* mid_name   = "slice-by-8";
    crc_raw_fn  large_fn = crc32e_ref_raw; const char* large_name = "slice-by-8";
    uint64_t small_cost = UINT64_MAX, mid_cost = UINT64_MAX, large_cost = UINT64_MAX;
    for (size_t i = 0; i < n; i++) {
        crc_backend_entry_t* e = &s_c32e_backends[i];
        if (!e->available) continue;
        const uint64_t cs = crc32e_cost_len_ns(e->fn, CRC_SMALL_LEN,
                                               CRC_SELECT_ITERS, CRC_SELECT_ROUNDS);
        if (small_cost == UINT64_MAX || cs * 100u < small_cost * (100u - CRC_CROSS_MARGIN)) {
            small_cost = cs; small_fn = e->fn; small_name = e->name;
        }
        const uint64_t cm = crc32e_cost_len_ns(e->fn, CRC_MID_LEN,
                                               CRC_SELECT_ITERS, CRC_SELECT_ROUNDS);
        if (mid_cost == UINT64_MAX || cm * 100u < mid_cost * (100u - CRC_CROSS_MARGIN)) {
            mid_cost = cm; mid_fn = e->fn; mid_name = e->name;
        }
        const uint64_t cl = crc32e_cost_len_ns(e->fn, CRC_SELECT_LEN,
                                               CRC_SELECT_ITERS, CRC_SELECT_ROUNDS);
        if (large_cost == UINT64_MAX || cl * 100u < large_cost * (100u - CRC_CROSS_MARGIN)) {
            large_cost = cl; large_fn = e->fn; large_name = e->name;
        }
    }

    /* Umbral corta->media: si la ruta corta nunca bate a la media (o es la
     * misma), se pliega y no hay banda corta (t1 = 0). */
    size_t t1 = 0u, t2 = 0u;
    if (small_fn != mid_fn) {
        t1 = crc32e_find_cross(small_fn, mid_fn, CRC_SMALL_LEN);
        if (t1 == 0u) { small_fn = mid_fn; small_name = mid_name; }
    }
    /* Umbral media->grande: si la ruta media nunca bate a la grande, se pliega
     * y no hay banda media (t2 = 0). Cota = ancla media (CRC_MID_LEN): el cruce
     * media->grande ha de quedar POR ENCIMA de la longitud en que la ruta media
     * resultó ser la más barata; si no, se estaría contradiciendo el ancla. */
    if (mid_fn != large_fn) {
        t2 = crc32e_find_cross(mid_fn, large_fn, CRC_MID_LEN);
        if (t2 == 0u) { mid_fn = large_fn; mid_name = large_name; }
    }
    /* Coherencia final: una banda sin umbral propio no existe. */
    if (small_fn == mid_fn)   { t1 = 0u; small_fn = mid_fn; small_name = mid_name; }
    if (mid_fn == large_fn)   { t2 = 0u; mid_fn = large_fn; mid_name = large_name; }

    /* Ruta única (p. ej. AArch64 con la instrucción CRC IEEE de ARMv8-A, que
     * gana a cualquier longitud): despacho desactivado. */
    if (t1 == 0u && t2 == 0u) {
        crc32e_publish(large_name, large_fn, large_name, large_fn,
                       large_name, large_fn, 0u, 0u);
        return;
    }
    crc32e_publish(large_name, large_fn, mid_name, mid_fn,
                   small_name, small_fn, t1, t2);
}

static void init_all(void) {
    /* ---- Fase 1: estado mínimo correcto, sin I/O externa ---- */
    crc_init();
    crc16_init();
    crc32e_init();
    crc_build_skip(s_skip64,   64u);
    crc_build_skip(s_skip128, 128u);
    crc_build_skip(s_skip192, 192u);
    crc_build_skip(s_skip256, 256u);
    crc_build_skip(s_skip512, 512u);
    crc_build_skip(s_skip768, 768u);
    crc_build_skip(s_skip1024, 1024u);
    crc_build_skip(s_skip2048, 2048u);
    crc_build_skip(s_skip3072, 3072u);
    gf_build_tables();

    memset(&s_caps, 0, sizeof(s_caps));
    s_caps.crc32c_backend = "slice-by-8";
    s_caps.crc32_backend  = "slice-by-8";
    s_caps.fec_backend    = "scalar";
    s_gf_name = "scalar";
    atomic_store_explicit(&s_gf_fn, gf_muladd_scalar, memory_order_relaxed);
    atomic_store_explicit(&s_crc_name, "slice-by-8", memory_order_relaxed);
    atomic_store_explicit(&s_c32e_name, "slice-by-8", memory_order_relaxed);
    atomic_store_explicit(&s_c32e_small_name, "slice-by-8", memory_order_relaxed);
    atomic_store_explicit(&s_c32e_small_fn, crc32e_ref_raw, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_mid_name, "slice-by-8", memory_order_relaxed);
    atomic_store_explicit(&s_c32e_mid_fn, crc32e_ref_raw, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_crossover, (size_t)0, memory_order_relaxed);
    atomic_store_explicit(&s_c32e_crossover2, (size_t)0, memory_order_relaxed);

    /* Punto de publicación: a partir de aquí el sistema es utilizable y
     * reentrante. Los lectores concurrentes obtienen la referencia (lenta
     * pero exacta) en lugar de bloquearse en pthread_once. Se publica el CRC
     * de la PDU (IEEE) ANTES que el heredado (CRC-32C) para que todo lector
     * que observe s_crc_fn no NULL tenga garantizado también s_c32e_fn. */
    atomic_store_explicit(&s_c32e_fn, crc32e_ref_raw, memory_order_release);
    atomic_store_explicit(&s_crc_fn, crc_ref_raw, memory_order_release);

    /* ---- Fase 2: detección y activación de rutas aceleradas ---- */
#if CRT_X86
    cpu_detect_x86(&s_caps);
#endif
#if CRT_ARM64 || CRT_ARM32
    cpu_detect_arm(&s_caps);
#endif
#if CRT_RV64
    cpu_detect_riscv(&s_caps);
#endif

#if CRT_X86
    if (s_caps.isa_avx512bw && s_caps.isa_avx512f && gf_kernel_verify(gf_muladd_avx512)) {
        s_gf_name = "avx512";
        atomic_store_explicit(&s_gf_fn, gf_muladd_avx512, memory_order_release);
    } else if (s_caps.isa_avx2 && gf_kernel_verify(gf_muladd_avx2)) {
        s_gf_name = "avx2";
        atomic_store_explicit(&s_gf_fn, gf_muladd_avx2, memory_order_release);
    }
#endif
#if CRT_NEON
    if (gf_kernel_verify(gf_muladd_neon)) {
        s_gf_name = "neon";
        atomic_store_explicit(&s_gf_fn, gf_muladd_neon, memory_order_release);
    }
#endif
    s_caps.fec_backend = s_gf_name;
    s_caps.fec_simd    = (strcmp(s_gf_name, "scalar") != 0);

    crc_verify_candidate("sw16", crc_sw16_impl);
#if CRT_X86
    if (s_caps.isa_sse42)  crc_verify_candidate("sse4.2-x4", crc_sse42_impl);
    if (s_caps.isa_pclmul) crc_verify_candidate("pclmul", crc_pclmul_impl);
    if (s_caps.isa_avx2)   crc_verify_candidate("avx2-sw16", crc_avx2_impl);
    if (s_caps.isa_avx512f && s_caps.isa_vpclmul) crc_verify_candidate("vpclmulqdq", crc_vpclmul_impl);
#endif
#if CRT_NEON
    crc_verify_candidate("neon-sw16", crc_neon_impl);
#endif
#if CRT_ARM64
    if (s_arm_crc) crc_verify_candidate("armv8-crc", crc_armv8_impl);
#endif
#if CRT_RV_ZBC
    if (s_caps.isa_rv_zbc) crc_verify_candidate("rv-zbc", crc_rv_zbc_impl);
#endif
    crc_select_fastest();

    /* ---- CRC-32/IEEE 802.3: candidatos y selección (independientes) ---- */
    crc32e_verify_candidate("sw16", crc32e_sw16_impl);
#if CRT_X86
    if (s_caps.isa_avx2)   crc32e_verify_candidate("avx2-sw16", crc32e_avx2_impl);
    if (s_caps.isa_pclmul) crc32e_verify_candidate("pclmul", crc32e_pclmul_impl);
    if (s_caps.isa_avx512f && s_caps.isa_vpclmul) crc32e_verify_candidate("vpclmul", crc32e_vpclmul_impl);
#endif
#if CRT_NEON
    crc32e_verify_candidate("neon-sw16", crc32e_neon_impl);
#endif
#if CRT_ARM64
    if (s_arm_crc) crc32e_verify_candidate("armv8-crc", crc32e_armv8_impl);
    if (s_caps.armv8_crypto) crc32e_verify_candidate("pmull", crc32e_pmull_impl);
#endif
#if CRT_RV_ZBC
    if (s_caps.isa_rv_zbc) crc32e_verify_candidate("rv-zbc", crc32e_rv_zbc_impl);
#endif
    crc32e_select_fastest();
}

/* ================================================================== */
/* 8. API pública                                                      */
/* ================================================================== */

API status_t hwaccel_init(void) {
    ensure_init();
    return SUCCESS;
}

/* ---------------- CRC-32/IEEE 802.3 (CRC de la PDU EtherTux) --------- *
 * Semántica de registro: `seed` y valor de retorno son el REGISTRO del CRC
 * (sin inversión inicial ni final), de modo que la forma `_raw` es
 * encadenable y bit-exacta entre todos los backends. `crc32` aplica
 * init=0xFFFFFFFF y xorout=0xFFFFFFFF (CRC-32/Ethernet estándar):
 *     crc32("123456789", 9) == 0xCBF43926u.
 *
 * Despacho por longitud (crossover EtherTux): hasta tres bandas congeladas en
 * init (corta / media / grande). Para cada longitud `len` se elige:
 *   len <  crossover            -> ruta corta
 *   crossover <= len < cross2   -> ruta media (o grande si cross2 == 0)
 *   len >= crossover2           -> ruta grande
 * (con crossover o crossover2 a 0 cuando esa banda no existe). Todas las rutas
 * son bit-exactas, por lo que el resultado NO depende de la longitud elegida ni
 * del hardware: sólo cambia cuál (ya congelada en init) se invoca. Los umbrales
 * y los punteros se leen tras la carga acquire del centinela s_c32e_fn, de modo
 * que un lector concurrente nunca observa estado parcial. WCET: 1 carga acquire
 * + 2 cargas relajadas (umbrales) + hasta 2 comparaciones + (eventual) 1 carga
 * relajada del puntero + 1 salto indirecto; sin bucles ni bloqueos. */
API uint32_t crc32_raw(uint32_t seed, const void* data, size_t len) {
    if (len == 0u) return seed;
    crc_raw_fn fn = atomic_load_explicit(&s_c32e_fn, memory_order_acquire);
    if (CRT_UNLIKELY(fn == NULL)) {
        init_slow();
        fn = atomic_load_explicit(&s_c32e_fn, memory_order_acquire);
    }
    const size_t crossover = atomic_load_explicit(&s_c32e_crossover, memory_order_relaxed);
    if (crossover != 0u && len < crossover) {
        fn = atomic_load_explicit(&s_c32e_small_fn, memory_order_relaxed);
    } else {
        const size_t crossover2 = atomic_load_explicit(&s_c32e_crossover2, memory_order_relaxed);
        if (crossover2 != 0u && len < crossover2) {
            fn = atomic_load_explicit(&s_c32e_mid_fn, memory_order_relaxed);
        }
    }
    return fn(seed, data, len);
}

/* Diagnóstico del despacho por longitud (congelado en init): nombre de la ruta
 * corta y umbral corta->media en bytes (0 = sin banda corta), y nombre de la
 * ruta media y umbral media->grande (0 = sin banda media). Para tests y trazas. */
API const char* crc32_small_backend(void) {
    ensure_init();
    return atomic_load_explicit(&s_c32e_small_name, memory_order_acquire);
}

API size_t crc32_crossover(void) {
    ensure_init();
    return atomic_load_explicit(&s_c32e_crossover, memory_order_relaxed);
}

API const char* crc32_mid_backend(void) {
    ensure_init();
    return atomic_load_explicit(&s_c32e_mid_name, memory_order_acquire);
}

API size_t crc32_crossover2(void) {
    ensure_init();
    return atomic_load_explicit(&s_c32e_crossover2, memory_order_relaxed);
}

API uint32_t crc32(const void* data, size_t len) {
    return ~crc32_raw(0xFFFFFFFFu, data, len);
}

API uint32_t crc32_sw_raw(uint32_t seed, const void* data, size_t len) {
    ensure_init();
    return crc32e_ref_raw(seed, data, len);
}

API uint32_t crc32_sw(const void* data, size_t len) {
    return ~crc32_sw_raw(0xFFFFFFFFu, data, len);
}

API uint32_t crc32_sw16_raw(uint32_t seed, const void* data, size_t len) {
    ensure_init();
    return crc32e_sw16_impl(seed, data, len);
}

#if CRT_X86
API uint32_t crc32_sw16_avx2(uint32_t seed, const void* data, size_t len) {
    ensure_init();
    if (!s_caps.isa_avx2) return crc32e_ref_raw(seed, data, len);
    return crc32e_avx2_impl(seed, data, len);
}
#endif
#if CRT_NEON
API uint32_t crc32_sw16_neon(uint32_t seed, const void* data, size_t len) {
    ensure_init();
    return crc32e_neon_impl(seed, data, len);
}
#endif

API const char* crc32_active_backend(void) {
    ensure_init();
    return atomic_load_explicit(&s_c32e_name, memory_order_acquire);
}

API uint32_t crc32_selftest(const char** first_failing) {
    ensure_init();
    if (first_failing != NULL) *first_failing = NULL;
    uint32_t failures = 0u;
    bool active_failed = false;
    const char* active = atomic_load_explicit(&s_c32e_name, memory_order_acquire);

    for (size_t i = 0; i < sizeof(s_c32e_backends) / sizeof(s_c32e_backends[0]); i++) {
        crc_backend_entry_t* e = &s_c32e_backends[i];
        if (!e->available) continue;
        if (!crc32e_backend_verify(e->fn)) {
            failures++;
            e->available = false;
            if (first_failing != NULL && *first_failing == NULL) *first_failing = e->name;
            if (strcmp(e->name, active) == 0) active_failed = true;
        }
    }
    if (active_failed) crc32e_activate("slice-by-8", crc32e_ref_raw);
    return failures;
}

API status_t crc32_force_backend(const char* name) {
    if (name == NULL) return ERROR_INVALID;
    ensure_init();
    crc_backend_entry_t* e = crc32e_backend_find(name);
    if (e == NULL || !e->available) return ERROR_NOTSUP;
    if (!crc32e_backend_verify(e->fn)) {
        e->available = false;
        crc32e_activate("slice-by-8", crc32e_ref_raw);
        return ERROR_CORRUPT;
    }
    crc32e_activate(e->name, e->fn);
    return SUCCESS;
}

/* ---------------- CRC-32C (Castagnoli) — SOPORTE HEREDADO ------------- */

API uint32_t crc32c_raw(uint32_t seed, const void* data, size_t len) {
    if (len == 0u) return seed;
    crc_raw_fn fn = atomic_load_explicit(&s_crc_fn, memory_order_acquire);
    if (CRT_UNLIKELY(fn == NULL)) {
        init_slow();
        fn = atomic_load_explicit(&s_crc_fn, memory_order_acquire);
    }
    return fn(seed, data, len);
}

API uint32_t crc32c(const void* data, size_t len) {
    return ~crc32c_raw(0xFFFFFFFFu, data, len);
}

API uint32_t crc32c_sw_raw(uint32_t seed, const void* data, size_t len) {
    ensure_init();
    return crc_ref_raw(seed, data, len);
}

API uint32_t crc32c_sw(const void* data, size_t len) {
    return ~crc32c_sw_raw(0xFFFFFFFFu, data, len);
}

API uint32_t crc32c_sw16_raw(uint32_t seed, const void* data, size_t len) {
    ensure_init();
    return crc_sw16_impl(seed, data, len);
}

#if CRT_X86
API uint32_t crc32c_sw16_avx2(uint32_t seed, const void* data, size_t len) {
    ensure_init();
    if (!s_caps.isa_avx2) return crc_ref_raw(seed, data, len);
    return crc_avx2_impl(seed, data, len);
}
#endif
#if CRT_NEON
API uint32_t crc32c_sw16_neon(uint32_t seed, const void* data, size_t len) {
    ensure_init();
    return crc_neon_impl(seed, data, len);
}
#endif

API const char* crc32c_active_backend(void) {
    ensure_init();
    return atomic_load_explicit(&s_crc_name, memory_order_acquire);
}

API const char* fec_active_backend(void) {
    ensure_init();
    return s_gf_name;
}

API uint32_t crc32c_selftest(const char** first_failing) {
    ensure_init();
    if (first_failing != NULL) *first_failing = NULL;
    uint32_t failures = 0u;
    bool active_failed = false;
    const char* active = atomic_load_explicit(&s_crc_name, memory_order_acquire);

    for (size_t i = 0; i < sizeof(s_crc_backends) / sizeof(s_crc_backends[0]); i++) {
        crc_backend_entry_t* e = &s_crc_backends[i];
        if (!e->available) continue;
        if (!crc_backend_verify(e->fn)) {
            failures++;
            e->available = false;
            if (first_failing != NULL && *first_failing == NULL) *first_failing = e->name;
            if (strcmp(e->name, active) == 0) active_failed = true;
        }
    }
    if (active_failed) crc_activate("slice-by-8", crc_ref_raw);
    return failures;
}

API status_t crc32c_force_backend(const char* name) {
    if (name == NULL) return ERROR_INVALID;
    ensure_init();
    crc_backend_entry_t* e = crc_backend_find(name);
    if (e == NULL || !e->available) return ERROR_NOTSUP;
    if (!crc_backend_verify(e->fn)) {
        e->available = false;
        crc_activate("slice-by-8", crc_ref_raw);
        return ERROR_CORRUPT;
    }
    crc_activate(e->name, e->fn);
    return SUCCESS;
}

API const hw_caps_t* hw_caps(void) {
    ensure_init();
    return &s_caps;
}

/* Nombres de interfaz seguros: sin traversal ni inyección de ruta en sysfs. */
static bool ifname_valid(const char* s) {
    if (s == NULL || s[0] == '\0') return false;
    size_t n = strlen(s);
    if (n >= IFNAMSIZ) return false;
    if (strcmp(s, ".") == 0 || strcmp(s, "..") == 0) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '/' || ch == '\\' || ch <= 0x20u || ch == 0x7Fu) return false;
    }
    return true;
}

API status_t hw_caps_for_interface(const char* ifname, hw_caps_t* out) {
    if (out == NULL || !ifname_valid(ifname)) return ERROR_INVALID;
    ensure_init();
    memcpy(out, &s_caps, sizeof(*out));
    out->phc = false;
    out->launch_time = false;
    out->is_usb_bus = false;
    out->is_native_pcie = false;
    out->phc_clock_id = 0;
    out->has_ptp_multicast = false;
    out->max_mtu = 1500;

#if defined(__linux__)
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return ERROR_IO;

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    memcpy(ifr.ifr_name, ifname, strlen(ifname));

    status_t st = SUCCESS;
    char driver[33] = { 0 };
    char bus[33] = { 0 };

    if (ioctl(fd, SIOCGIFMTU, &ifr) == 0) {
        out->max_mtu = ifr.ifr_mtu;
    } else {
        st = (errno == ENODEV) ? ERROR_NOTSUP : ERROR_IO;
        goto done;
    }

    struct ethtool_drvinfo drv;
    memset(&drv, 0, sizeof(drv));
    drv.cmd = ETHTOOL_GDRVINFO;
    ifr.ifr_data = (void*)&drv;
    if (ioctl(fd, SIOCETHTOOL, &ifr) == 0) {
        memcpy(driver, drv.driver, 32);
        memcpy(bus, drv.bus_info, 32);
        out->is_usb_bus = (strstr(bus, "usb") != NULL);
        out->is_native_pcie = !out->is_usb_bus && bus[0] != '\0' &&
                              (strchr(bus, ':') != NULL);
    }

    struct ethtool_ts_info ts;
    memset(&ts, 0, sizeof(ts));
    ts.cmd = ETHTOOL_GET_TS_INFO;
    ifr.ifr_data = (void*)&ts;
    if (ioctl(fd, SIOCETHTOOL, &ifr) == 0) {
        out->phc = (ts.phc_index >= 0);
        out->phc_clock_id = out->phc ? (uint64_t)ts.phc_index : 0u;
        out->launch_time = out->phc &&
                           (strncmp(driver, "igc", 3) == 0 ||
                            strncmp(driver, "igb", 3) == 0);
    }

    if (!out->is_usb_bus && !out->is_native_pcie) {
        char path[128], link[512];
        snprintf(path, sizeof(path), "/sys/class/net/%s/device", ifname);
        ssize_t r = readlink(path, link, sizeof(link) - 1u);
        if (r > 0) {
            link[r] = '\0';
            out->is_usb_bus = (strstr(link, "usb") != NULL);
            out->is_native_pcie = !out->is_usb_bus &&
                                  (strstr(link, "pci") != NULL ||
                                   strstr(link, "0000:") != NULL);
        }
    }

done:
    close(fd);
    return st;
#else
    return ERROR_NOTSUP;
#endif
}

/* ================================================================== */
/* 8-bis. Timestamping de HARDWARE (PHC) — NUNCA bloqueante            */
/* ================================================================== */

#ifndef FD_TO_CLOCKID
#define TUXWARP_CLOCKFD_KIND 3
#define FD_TO_CLOCKID(fd) ((~(clockid_t)(fd) << 3) | TUXWARP_CLOCKFD_KIND)
#endif

static inline bool ts_clock_gettime(clockid_t clk, struct timespec* ts) {
    for (int retry = 0; retry < 3; retry++) {
        if (clock_gettime(clk, ts) == 0) return true;
        if (errno != EINTR) return false;
    }
    return false;
}

API uint64_t tx_timestamp_ns(void) {
    struct timespec ts;
    if (CRT_UNLIKELY(!ts_clock_gettime(CLOCK_MONOTONIC, &ts))) return 0u;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

API bool hwaccel_has_hw_timestamp(const char* ifname) {
    if (!ifname_valid(ifname)) return false;
    ensure_init();
#if defined(__linux__) && !TUXWARP_HWACCEL_MINIMAL
    char path[128];
    int n = snprintf(path, sizeof(path),
                     "/sys/class/net/%s/device/ptp", ifname);
    if (n <= 0 || (size_t)n >= sizeof(path)) return false;
    char link[512];
    ssize_t r = readlink(path, link, sizeof(link) - 1u);
    return r > 0;
#else
    (void)ifname;
    return false;
#endif
}

API status_t tx_hw_timestamp_ns(const char* ifname, uint64_t* out) {
    ensure_init();
    if (out != NULL) *out = 0u;

    /* Fallback: sin ifname → monotónico puro. */
    if (ifname == NULL || ifname[0] == '\0') {
        if (out != NULL) *out = tx_timestamp_ns();
        return SUCCESS;
    }
    if (!ifname_valid(ifname)) return ERROR_INVALID;

#if defined(__linux__)
    /* (1) Existencia de la interfaz (instantáneo). */
    if (if_nametoindex(ifname) == 0u) return ERROR_INVALID;

    /* (2) Índice PHC vía ethtool. SOCK_DGRAM + SOCK_NONBLOCK:
     *     no requiere CAP_NET_RAW; EOPNOTSUPP inmediato si el driver no
     *     soporta ETHTOOL_GET_TS_INFO. */
    int sfd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (sfd < 0) return ERROR_NOTSUP;

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);

    struct ethtool_ts_info ts;
    memset(&ts, 0, sizeof(ts));
    ts.cmd = ETHTOOL_GET_TS_INFO;
    ts.phc_index = -1;
    ifr.ifr_data = (void*)&ts;

    int rc = ioctl(sfd, SIOCETHTOOL, &ifr);
    close(sfd);

    if (rc != 0)                                        return ERROR_NOTSUP;
    if (ts.phc_index < 0)                               return ERROR_NOTSUP;
    if ((ts.so_timestamping & SOF_TIMESTAMPING_TX_HARDWARE) == 0)
                                                        return ERROR_NOTSUP;

    /* (3) Abrir /dev/ptpN en modo no bloqueante. */
    char path[32];
    int n = snprintf(path, sizeof(path), "/dev/ptp%d", (int)ts.phc_index);
    if (n <= 0 || (size_t)n >= sizeof(path))            return ERROR_NOTSUP;

    int pfd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (pfd < 0)                                        return ERROR_NOTSUP;

    /* (4) Leer el reloj y cerrar SIEMPRE el fd. */
    clockid_t clk = (clockid_t)FD_TO_CLOCKID(pfd);
    struct timespec tp;
    bool ok = ts_clock_gettime(clk, &tp);
    close(pfd);

    if (!ok)                                            return ERROR_NOTSUP;
    if (out != NULL) *out = (uint64_t)tp.tv_sec * 1000000000ULL
                          + (uint64_t)tp.tv_nsec;
    return SUCCESS;
#else
    (void)ifname;
    return ERROR_NOTSUP;
#endif
}

/* ================================================================== */
/* 9. FEC Reed-Solomon sistemático RS(N,K) — Cauchy MDS                */
/* ================================================================== */
/*
 * G = [I_K ; C],  C[p][j] = 1 / ((K+p) XOR j).
 * Toda submatriz cuadrada de [I;C] es invertible => código MDS.
 *
 * Decodificación: solo se resuelven los d DATOS ausentes con un sistema d×d
 * (d <= min(K, N-K)). Paridades ausentes se recomputan desde datos completos.
 * Verificación opcional: recomputar paridades SUPERVIVIENTES y comparar.
 */

API status_t rs_encode(uint8_t k, uint8_t n,
                       const uint8_t* const* data,
                       uint8_t* const* parity,
                       uint32_t len) {
    if (k == 0u || n <= k || n > RS_MAX_N) return ERROR_INVALID;
    if (data == NULL || parity == NULL)    return ERROR_INVALID;
    const unsigned m = (unsigned)(n - k);
    for (unsigned j = 0; j < k; j++) if (data[j]   == NULL) return ERROR_INVALID;
    for (unsigned p = 0; p < m; p++) if (parity[p] == NULL) return ERROR_INVALID;
    ensure_init();
    if (len == 0u) return SUCCESS;

    const gf_muladd_fn fn = atomic_load_explicit(&s_gf_fn, memory_order_relaxed);
    const size_t total = (size_t)len;

    for (size_t off = 0; off < total; off += TUXWARP_RS_TILE) {
        const size_t t = (total - off < TUXWARP_RS_TILE) ? (total - off) : TUXWARP_RS_TILE;
        for (unsigned p = 0; p < m; p++) {
            uint8_t* dst = parity[p] + off;
            memset(dst, 0, t);
            for (unsigned j = 0; j < k; j++) {
                gf_muladd_k(fn, rs_coef(k, p, j), data[j] + off, dst, t);
            }
        }
    }
    return SUCCESS;
}

API status_t rs_decode(uint8_t k, uint8_t n,
                       uint8_t* const* blocks,
                       const bool* present,
                       uint32_t len) {
    if (k == 0u || n <= k || n > RS_MAX_N) return ERROR_INVALID;
    if (blocks == NULL || present == NULL) return ERROR_INVALID;
    for (unsigned i = 0; i < n; i++) if (blocks[i] == NULL) return ERROR_INVALID;
    ensure_init();

    const unsigned m = (unsigned)(n - k);
    unsigned erased = 0u, d = 0u;
    for (unsigned i = 0; i < n; i++) {
        if (!present[i]) { erased++; if (i < k) d++; }
    }
    if (erased > m)   return ERROR_CORRUPT;
    if (erased == 0u) return SUCCESS;
    if (d > RS_MAX_D) return ERROR_CORRUPT;

    const gf_muladd_fn fn = atomic_load_explicit(&s_gf_fn, memory_order_relaxed);
    const size_t total = (size_t)len;

    unsigned jd[RS_MAX_D];
    unsigned ps[RS_MAX_D];
    unsigned mp[RS_MAX_N];
    unsigned nps = 0u, nmp = 0u;
    d = 0u;
    for (unsigned j = 0; j < k; j++) if (!present[j]) jd[d++] = j;
    for (unsigned p = 0; p < m; p++) {
        if (present[k + p]) { if (nps < d) ps[nps++] = p; }
        else                { mp[nmp++] = p; }
    }
    if (nps != d) return ERROR_CORRUPT;

    uint8_t CRT_ALIGNED(64) aug[RS_MAX_D][2u * RS_MAX_D];
    if (d > 0u) {
        for (unsigned r = 0; r < d; r++) {
            memset(aug[r], 0, 2u * d);
            for (unsigned u = 0; u < d; u++) aug[r][u] = rs_coef(k, ps[r], jd[u]);
            aug[r][d + r] = 1u;
        }
        for (unsigned col = 0; col < d; col++) {
            unsigned piv = col;
            while (piv < d && aug[piv][col] == 0u) piv++;
            if (piv == d) return ERROR_CORRUPT;
            if (piv != col) {
                uint8_t tmp[2u * RS_MAX_D];
                memcpy(tmp,      aug[col], 2u * d);
                memcpy(aug[col], aug[piv], 2u * d);
                memcpy(aug[piv], tmp,      2u * d);
            }
            const uint8_t* srow = s_gf_mul[gf_inv_i(aug[col][col])];
            for (unsigned t = 0; t < 2u * d; t++) aug[col][t] = srow[aug[col][t]];
            for (unsigned r = 0; r < d; r++) {
                if (r == col) continue;
                const uint8_t f = aug[r][col];
                if (f == 0u) continue;
                const uint8_t* frow = s_gf_mul[f];
                for (unsigned t = 0; t < 2u * d; t++) aug[r][t] ^= frow[aug[col][t]];
            }
        }
    }

    uint8_t CRT_ALIGNED(64) T[RS_MAX_D][TUXWARP_RS_TILE];
    for (size_t off = 0; off < total; off += TUXWARP_RS_TILE) {
        const size_t t = (total - off < TUXWARP_RS_TILE) ? (total - off) : TUXWARP_RS_TILE;

        if (d > 0u) {
            for (unsigned r = 0; r < d; r++) {
                memcpy(T[r], blocks[k + ps[r]] + off, t);
                for (unsigned j = 0; j < k; j++) {
                    if (!present[j]) continue;
                    gf_muladd_k(fn, rs_coef(k, ps[r], j), blocks[j] + off, T[r], t);
                }
            }
            for (unsigned u = 0; u < d; u++) {
                uint8_t* dst = blocks[jd[u]] + off;
                memset(dst, 0, t);
                for (unsigned r = 0; r < d; r++) {
                    gf_muladd_k(fn, aug[u][d + r], T[r], dst, t);
                }
            }
        }
        for (unsigned i = 0; i < nmp; i++) {
            const unsigned p = mp[i];
            uint8_t* dst = blocks[k + p] + off;
            memset(dst, 0, t);
            for (unsigned j = 0; j < k; j++) {
                gf_muladd_k(fn, rs_coef(k, p, j), blocks[j] + off, dst, t);
            }
        }
    }

#if TUXWARP_RS_DECODE_VERIFY
    if (total > 0u) {
        uint8_t CRT_ALIGNED(64) chk[TUXWARP_RS_TILE];
        for (unsigned p = 0; p < m; p++) {
            if (!present[k + p]) continue;
            for (size_t off = 0; off < total; off += TUXWARP_RS_TILE) {
                const size_t t = (total - off < TUXWARP_RS_TILE) ? (total - off) : TUXWARP_RS_TILE;
                memset(chk, 0, t);
                for (unsigned j = 0; j < k; j++) {
                    gf_muladd_k(fn, rs_coef(k, p, j), blocks[j] + off, chk, t);
                }
                if (memcmp(chk, blocks[k + p] + off, t) != 0) return ERROR_CORRUPT;
            }
        }
    }
#endif
    return SUCCESS;
}

/* ================================================================== */
/* 10. Autodiagnóstico integral (CRC + GF + RS)                        */
/* ================================================================== */

API uint32_t hwaccel_selftest(void) {
    ensure_init();
    uint32_t failures = crc32_selftest(NULL) + crc32c_selftest(NULL);

    for (unsigned a = 1; a < 256u; a++) {
        if (s_gf_mul[a][gf_inv_i((uint8_t)a)] != 1u) { failures++; break; }
    }

    enum { L = 96 };
    const uint8_t k = 8u;
    const uint8_t n = (RS_MAX_N >= 16u) ? 16u : (uint8_t)RS_MAX_N;
    if (n > k) {
        uint8_t data[RS_MAX_N][L], parity[RS_MAX_N][L], blocks[RS_MAX_N][L];
        const uint8_t* dp[RS_MAX_N];
        uint8_t* pp[RS_MAX_N];
        uint8_t* bp[RS_MAX_N];
        bool present[RS_MAX_N];
        uint32_t x = 0xDEADBEEFu;

        for (unsigned i = 0; i < k; i++) {
            for (unsigned j = 0; j < L; j++) {
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                data[i][j] = (uint8_t)x;
            }
            dp[i] = data[i];
        }
        for (unsigned p = 0; p < (unsigned)(n - k); p++) pp[p] = parity[p];

        if (rs_encode(k, n, dp, pp, L) != SUCCESS) failures++;

        for (unsigned i = 0; i < n; i++) {
            memcpy(blocks[i], (i < k) ? data[i] : parity[i - k], L);
            bp[i] = blocks[i];
            present[i] = true;
        }
        const unsigned ndrop = ((unsigned)(n - k) >= k) ? k : (unsigned)(n - k);
        for (unsigned i = 0; i < ndrop; i++) {
            present[i] = false;
            memset(blocks[i], 0xAA, L);
        }
        if (rs_decode(k, n, bp, present, L) != SUCCESS) {
            failures++;
        } else {
            for (unsigned i = 0; i < n; i++) {
                const uint8_t* ref = (i < k) ? data[i] : parity[i - k];
                if (memcmp(blocks[i], ref, L) != 0) { failures++; break; }
            }
        }
    }
    return failures;
}