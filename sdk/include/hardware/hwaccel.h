/*
 * hwaccel.h — HAL de aceleración por hardware de libtuxwarp (C11 / C++11).
 *
 * Capa de abstracción que detecta EN TIEMPO DE EJECUCIÓN las capacidades de la
 * plataforma y selecciona la mejor implementación verificada, sin romper la
 * portabilidad. Base de EtherTux (CRC de trama, FEC Reed-Solomon y
 * timestamping) y reutilizable por cualquier otro subsistema.
 *
 * CRC-32C DE TRAMA
 * ----------------
 *   Castagnoli, polinomio reflejado 0x82F63B78. Es la ÚNICA variante con
 *   instrucción dedicada en x86-64 y ARM, lo que garantiza el mismo polinomio
 *   en todos los nodos del bus.
 *     · x86-64   : SSE4.2 `crc32` en 4 flujos sobre lanes CONTIGUOS dentro de
 *                  superbloques fijos (1024 B → 4×256 B; 256 B → 4×64 B).
 *     · AArch64  : extensión CRC de ARMv8-A (`crc32cb/h/w/x`), mismo esquema.
 *     · Fallback : slice-by-16 (16 tablas) y slice-by-8 (referencia).
 *   Ningún backend se activa sin reproducir BIT-EXACTAMENTE la referencia en
 *   esta CPU (32 longitudes × 4 semillas). Si falla, se descarta.
 *
 * FEC REED-SOLOMON
 * ----------------
 *   GF(2^8), polinomio 0x11D. Código SISTEMÁTICO RS(N,K) con matriz de Cauchy
 *   C[p][j] = 1 / ((K+p) XOR j). Toda submatriz cuadrada de [I;C] es invertible
 *   ⇒ MDS: CUALQUIER conjunto de K bloques presentes reconstruye el mensaje.
 *     · Codificación : combinación lineal, kernel GF vectorizado por nibble +
 *                      shuffle (AVX-512BW 64 B/iter, AVX2 32 B/iter, NEON 32
 *                      B/iter, ARMv7 vtbl2 16 B/iter, tabla completa escalar).
 *     · Decodificación: BORRADOS. Solo se resuelven los d DATOS ausentes con
 *                      un sistema d×d (d ≤ min(K,N-K)), no K×K. Gauss-Jordan
 *                      una vez + producto por TILE con working set en L1.
 *     · Integridad   : se recomputan las paridades SUPERVIVIENTES; discrepancia
 *                      ⇒ ERROR_CORRUPT (nunca se devuelven datos falsos).
 *
 * TIMESTAMPING — DOS FUNCIONES CON GARANTÍAS DISTINTAS
 * ----------------------------------------------------
 *   · tx_timestamp_ns()       Sello de trama normal. Reloj MONOTÓNICO.
 *                              NUNCA toca la red, NUNCA bloquea.
 *   · tx_hw_timestamp_ns()    Reloj de HARDWARE (PHC) de una interfaz.
 *                              NUNCA abre AF_PACKET/SOCK_RAW. Sólo syscalls
 *                              no bloqueantes. Sin PHC ⇒ ERROR_NOTSUP en µs.
 *   · hwaccel_has_hw_timestamp()  Comprobación O(µs) sin abrir sockets.
 *
 * MODELO DE CONCURRENCIA Y DETERMINISMO
 * -------------------------------------
 *   · hwaccel_init() construye todo el estado. Debe invocarse en arranque.
 *   · Publicación temprana: lectores concurrentes ven la referencia software
 *     (exacta, más lenta) en lugar de bloquearse en pthread_once.
 *   · Path caliente lock-free: UNA carga atómica acquire + salto indirecto.
 *   · Tras hwaccel_init(), las funciones de datapath son async-signal-safe.
 *   · Thread-safe y reentrantes en todos los casos.
 */
#ifndef HWACCEL_H
#define HWACCEL_H

#include "api/abi.h"
#include "libtuxwarp/libtuxwarp.h"

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#if !defined(__cplusplus) && (!defined(__STDC_VERSION__) || __STDC_VERSION__ < 201112L)
#error "hwaccel.h requiere C11 (o C++11) para _Atomic y _Static_assert"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define HWACCEL_ABI_VERSION 1u

#if defined(__cplusplus)
#define HWACCEL_SA(cond, msg) static_assert(cond, msg)
#else
#define HWACCEL_SA(cond, msg) _Static_assert(cond, msg)
#endif

/* ------------------------------------------------------------------ */
/* Configuración                                                     */
/* ------------------------------------------------------------------ */

/*
 * TUXWARP_HWACCEL_MINIMAL=1 — modo CI puro.
 * Desactiva TODA lectura de sysfs/proc durante la detección de CPU. La HAL
 * funciona con cpuid/getauxval únicamente; las capacidades de red quedan
 * en "desconocido" pero NO se bloquea. Recomendado en CI sin /sys o /proc,
 * o en contenedores scratch. No afecta al CRC ni al FEC.
 */
#ifndef TUXWARP_HWACCEL_MINIMAL
#define TUXWARP_HWACCEL_MINIMAL 0
#endif

/*
 * Tamaño máximo de bloque RS(N,K).
 *
 * El máximo teórico de GF(2^8) es 255; se fija en 64 porque los búferes de
 * decodificación se reservan en PILA y deben caber en pilas pequeñas
 * (Cortex-A7 / A53 con 8–32 KiB). El datapath real usa RS(16,8) y RS(10,8).
 *
 * Con matriz de Cauchy, x = K+p ≤ N-1 ≤ 63 e y = j < K ≤ 63 son todos
 * distintos en GF(2^8), condición necesaria y suficiente para MDS.
 */
#ifndef RS_MAX_N
#define RS_MAX_N 64u
#endif
HWACCEL_SA(RS_MAX_N >= 2u && RS_MAX_N <= 255u,
           "RS_MAX_N debe estar en [2,255] (Cauchy sobre GF(2^8))");

/*
 * Cota del sistema a invertir en rs_decode: d ≤ min(K, N-K) ≤ floor(N/2).
 * La matriz aumentada es [d][2d], NO [N][N].
 */
#define RS_MAX_D (RS_MAX_N / 2u)

/*
 * Bytes de payload por tile. El working set de decodificación es
 * d·TILE + d·2d y debe permanecer en L1.
 *   256 → máximo rendimiento en datapath (L1 de 32 KiB).
 *    64 → perfil embebido con pila de 8 KiB.
 */
#ifndef TUXWARP_RS_TILE
#define TUXWARP_RS_TILE 256u
#endif
HWACCEL_SA(TUXWARP_RS_TILE >= 16u, "tile demasiado pequeno para los kernels SIMD");

/*
 * Recomprobación de paridad superviviente en rs_decode (detección de
 * corrupción no declarada). Coste O(len·K·paridades_presentes), solo en el
 * camino de pérdida. Desactivar únicamente si el CRC de trama ya cubre esa
 * garantía.
 */
#ifndef TUXWARP_RS_DECODE_VERIFY
#define TUXWARP_RS_DECODE_VERIFY 1
#endif

/*
 * Presupuesto máximo de pila de rs_decode. Se verifica EN COMPILACIÓN con la
 * fórmula exacta de los búferes automáticos. Si se excede, debe reducirse
 * TUXWARP_RS_TILE o RS_MAX_N.
 */
#ifndef TUXWARP_RS_STACK_MAX
#define TUXWARP_RS_STACK_MAX 16384u
#endif

#define RS_DECODE_STACK_BYTES (                                        \
      (2u * RS_MAX_D * RS_MAX_D)          /* aug[d][2d]              */ \
    + (RS_MAX_D * TUXWARP_RS_TILE)        /* T[d][TILE]              */ \
    + (TUXWARP_RS_TILE)                   /* chk[TILE] (verify)      */ \
    + (2u * RS_MAX_D)                     /* tmp de pivote           */ \
    + (2u * RS_MAX_D * sizeof(unsigned))  /* jd[], ps[]              */ \
    + (RS_MAX_N * sizeof(unsigned))       /* mp[]                    */ \
    + 192u )                              /* alineación 64 B + marco */

HWACCEL_SA(RS_DECODE_STACK_BYTES <= TUXWARP_RS_STACK_MAX,
           "pila de rs_decode excedida: reduzca TUXWARP_RS_TILE (p.ej. 64) o RS_MAX_N");

/* ------------------------------------------------------------------ */
/* Capacidades de la plataforma                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    /* --- Aceleración de datapath --- */
    bool        crc32c_hw;       /* TRUE si el backend activo es acelerado.
                                  * FALSE solo con la referencia "slice-by-8".
                                  * Para HW real comparar crc32c_backend con
                                  * "sse4.2-x4" o "armv8-crc". */
    const char* crc32c_backend;  /* backend activo (tabla abajo)             */
    bool        fec_simd;        /* FEC vectorizado (NEON/AVX2/AVX-512)      */
    const char* fec_backend;     /* "avx512"|"avx2"|"neon"|"scalar"          */
    bool        armv8_crypto;    /* HWCAP_AES && HWCAP_SHA2 (ambas)          */
    bool        phc;             /* PTP Hardware Clock en la interfaz        */
    bool        launch_time;     /* pacing TX por HW (heurística igb/igc)    */

    /* --- Identificación de la CPU --- */
    char        cpu_vendor[13];  /* "GenuineIntel"|"AuthenticAMD"|"ARM"|...  */
    char        cpu_brand[49];   /* nombre comercial / part number           */
    uint32_t    cpu_family;
    uint32_t    cpu_model;
    uint32_t    cpu_stepping;

    /* --- ISA x86-64 relevante para el datapath --- */
    bool        isa_sse42;
    bool        isa_pclmul;
    bool        isa_avx;
    bool        isa_avx2;
    bool        isa_avx512f;
    bool        isa_avx512vl;
    bool        isa_avx512bw;
    bool        isa_avx512dq;
    bool        isa_vpclmul;
    bool        isa_gfni;
    bool        isa_vaes;
    bool        isa_sha;
    bool        isa_aes;
    bool        isa_bmi2;
    bool        isa_adx;

    /* --- Capacidades de red --- */
    bool        is_usb_bus;      /* TRUE si el bus es USB (rechazo)          */
    bool        is_native_pcie;  /* TRUE si es PCIe/AXI nativo               */
    uint64_t    phc_clock_id;    /* Índice PHC del driver (0 si no hay).
                                  * NO es un clockid_t POSIX válido. */
    bool        has_ptp_multicast;
    uint32_t    max_mtu;         /* MTU VIGENTE (SIOCGIFMTU)                 */
} hw_caps_t;

/*
 * Backends de CRC-32C (valor de `crc32c_backend`):
 *
 *   "sse4.2-x4"   x86-64 — instrucción CRC32, 4 flujos contiguos.
 *   "armv8-crc"   AArch64 — extensión CRC de ARMv8-A, mismo esquema.
 *                 Solo se registra con HWCAP_CRC32 + verificación bit-exacta.
 *   "avx2-sw16"   x86-64 — slice-by-16 SW desenrollado a 32 B con prefetch.
 *   "neon-sw16"   ARM — slice-by-16 SW con carga vectorial de 16 B.
 *   "sw16"        slice-by-16 SW puro (16 tablas).
 *   "slice-by-8"  REFERENCIA, siempre disponible. Destino de la degradación
 *                 automática si el backend activo falla la verificación.
 *
 * Backends de FEC: "avx512" | "avx2" | "neon" | "scalar".
 */

/* ------------------------------------------------------------------ */
/* Arranque y autodiagnóstico                                        */
/* ------------------------------------------------------------------ */

API status_t hwaccel_init(void);
API uint32_t hwaccel_selftest(void);
API const hw_caps_t* hw_caps(void);
API status_t hw_caps_for_interface(const char* ifname, hw_caps_t* out);

/* ------------------------------------------------------------------ */
/* Sonda universal de capacidades de red (contrato, capa 0)           */
/*                                                                    */
/* La implementación de net_probe() NO forma parte de hwaccel.c: vive */
/* en net_probe.c para no arrastrar dependencias de sysfs/netlink al  */
/* datapath. Se declara aquí para que el contrato quede en la HAL.    */
/* ------------------------------------------------------------------ */

typedef enum {
    DRIVER_UNKNOWN = 0,
    DRIVER_IGB,
    DRIVER_IGC,
    DRIVER_IXGBE,
    DRIVER_E1000E,
    DRIVER_R8169,
    DRIVER_R8125,
    DRIVER_STMMAC,
    DRIVER_ENETC,
    DRIVER_LAN966X,
    DRIVER_MACB,
    DRIVER_TSNEP,
    DRIVER_COUNT
} net_driver_t;

typedef struct {
    net_driver_t driver_type;
    bool         has_hw_timestamp;
    bool         has_hw_rx_timestamp;
    bool         has_launch_time;
    bool         has_hw_taprio;
    uint32_t     hardware_queues;
    bool         is_usb_bus;
    bool         is_native_pcie;
    uint64_t     phc_clock_id;
    bool         has_ptp_multicast;
    uint32_t     max_mtu;
} net_caps_t;

API int net_probe(const char* ifname, net_caps_t* out);

/* ------------------------------------------------------------------ */
/* CRC-32C (Castagnoli, polinomio reflejado 0x82F63B78)               */
/* ------------------------------------------------------------------ */

API uint32_t crc32c(const void* data, size_t len);
API uint32_t crc32c_raw(uint32_t seed, const void* data, size_t len);
API uint32_t crc32c_sw     (const void* data, size_t len);
API uint32_t crc32c_sw_raw (uint32_t seed, const void* data, size_t len);
API uint32_t crc32c_sw16_raw(uint32_t seed, const void* data, size_t len);

#if defined(__x86_64__) || defined(_M_X64)
API uint32_t crc32c_sw16_avx2(uint32_t seed, const void* data, size_t len);
#endif
#if defined(__aarch64__) || \
    (defined(__arm__) && (defined(__ARM_NEON) || defined(__ARM_NEON__)))
API uint32_t crc32c_sw16_neon(uint32_t seed, const void* data, size_t len);
#endif

API const char* crc32c_active_backend(void);
API const char* fec_active_backend(void);
API uint32_t crc32c_selftest(const char** first_failing);
API status_t crc32c_force_backend(const char* name);

/* ------------------------------------------------------------------ */
/* Álgebra de GF(2^8) — polinomio primitivo 0x11D, generador 2         */
/* ------------------------------------------------------------------ */

API uint8_t gf8_mul(uint8_t a, uint8_t b);
API uint8_t gf8_inv(uint8_t a);

/* ------------------------------------------------------------------ */
/* FEC Reed-Solomon sistemático RS(N,K) sobre GF(2^8)                  */
/* ------------------------------------------------------------------ */

API status_t rs_encode(uint8_t k, uint8_t n,
                       const uint8_t* const* data,
                       uint8_t* const* parity,
                       uint32_t len);

API status_t rs_decode(uint8_t k, uint8_t n,
                       uint8_t* const* blocks,
                       const bool* present,
                       uint32_t len);

/* ------------------------------------------------------------------ */
/* Timestamping — dos funciones con garantías distintas               */
/* ------------------------------------------------------------------ */

API uint64_t tx_timestamp_ns(void);
API status_t tx_hw_timestamp_ns(const char* ifname, uint64_t* out);
API bool     hwaccel_has_hw_timestamp(const char* ifname);

#ifdef __cplusplus
}
#endif

#endif /* HWACCEL_H */