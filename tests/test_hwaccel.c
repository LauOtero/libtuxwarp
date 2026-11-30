/*
 * test_hwaccel.c — Validación de la HAL de aceleración por hardware.
 *
 * Comprueba, SIN requerir hardware de red:
 *   - CRC-32/IEEE 802.3 (CRC de la PDU) contra vector estándar y referencia SW,
 *   - CRC-32C (heredado) contra vector estándar y contra referencia software,
 *   - paridad de todos los backends CRC (IEEE y C) disponibles,
 *   - álgebra de GF(2^8),
 *   - codificación/decodificación FEC Reed-Solomon con borrados
 *     (RS(10,8), RS(16,8)), incluida reconstrucción total,
 *   - determinismo de la codificación,
 *   - detección de capacidades,
 *   - timestamping: monotónico vs hardware, NUNCA bloqueante.
 *
 * En CI sin NIC, sin /dev/ptp*, sin CAP_NET_RAW y sin /sys ni /proc,
 * TODOS los tests terminan en microsegundos.
 */
#include "hwaccel.h"
#include "libtuxwarp.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

static int test_count = 0;
static int test_passed = 0;

#define TEST_ASSERT(cond, msg) do { \
    test_count++; \
    if (cond) { \
        test_passed++; \
        printf("[PASS] %s\n", msg); \
    } else { \
        printf("[FAIL] %s\n", msg); \
    } \
} while (0)

static uint32_t rng_state = 0x12345678u;

static uint32_t rng_next(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

/* ------------------------------------------------------------------ */

static void test_crc32_ieee(void) {
    printf("\nRunning CRC-32/IEEE 802.3 tests...\n");

    const char* vector = "123456789";
    TEST_ASSERT(crc32(vector, 9u) == 0xCBF43926u,
                "CRC-32/IEEE(\"123456789\") should be 0xCBF43926");
    TEST_ASSERT(crc32_sw(vector, 9u) == 0xCBF43926u,
                "software CRC-32/IEEE should match the standard vector");
    TEST_ASSERT(crc32("", 0u) == 0u,
                "CRC-32/IEEE of empty input should be 0");

    uint8_t buf[517];
    for (size_t i = 0; i < sizeof(buf); i++) {
        buf[i] = (uint8_t)rng_next();
    }
    bool all_match = true;
    for (size_t len = 0; len <= sizeof(buf); len++) {
        if (crc32(buf, len) != crc32_sw(buf, len)) {
            all_match = false;
            break;
        }
    }
    TEST_ASSERT(all_match, "hardware and software CRC-32/IEEE should agree for all lengths");

    uint32_t before = crc32(buf, sizeof(buf));
    buf[100] ^= 0x01u;
    uint32_t after = crc32(buf, sizeof(buf));
    TEST_ASSERT(before != after, "CRC-32/IEEE should detect a single-bit change");

    /* El CRC de la PDU (IEEE) y el heredado (Castagnoli) usan polinomios
     * distintos y DEBEN dar valores distintos sobre la misma entrada. */
    TEST_ASSERT(crc32(vector, 9u) != crc32c(vector, 9u),
                "CRC-32/IEEE and CRC-32C should be distinct polynomials");
}

static void test_crc32c(void) {
    printf("\nRunning CRC-32C tests...\n");

    const char* vector = "123456789";
    TEST_ASSERT(crc32c(vector, 9u) == 0xE3069283u,
                "CRC-32C(\"123456789\") should be 0xE3069283");
    TEST_ASSERT(crc32c_sw(vector, 9u) == 0xE3069283u,
                "software CRC-32C should match the standard vector");
    TEST_ASSERT(crc32c("", 0u) == 0u,
                "CRC-32C of empty input should be 0");

    uint8_t buf[517];
    for (size_t i = 0; i < sizeof(buf); i++) {
        buf[i] = (uint8_t)rng_next();
    }
    bool all_match = true;
    for (size_t len = 0; len <= sizeof(buf); len++) {
        if (crc32c(buf, len) != crc32c_sw(buf, len)) {
            all_match = false;
            break;
        }
    }
    TEST_ASSERT(all_match, "hardware and software CRC-32C should agree for all lengths");

    uint32_t before = crc32c(buf, sizeof(buf));
    buf[100] ^= 0x01u;
    uint32_t after = crc32c(buf, sizeof(buf));
    TEST_ASSERT(before != after, "CRC-32C should detect a single-bit change");
}

static void test_gf8(void) {
    printf("\nRunning GF(2^8) tests...\n");

    TEST_ASSERT(gf8_mul(0u, 123u) == 0u, "0 * x should be 0");
    TEST_ASSERT(gf8_mul(1u, 123u) == 123u, "1 * x should be x");

    bool inverse_ok = true;
    for (unsigned a = 1; a < 256; a++) {
        uint8_t inv = gf8_inv((uint8_t)a);
        if (gf8_mul((uint8_t)a, inv) != 1u) {
            inverse_ok = false;
            break;
        }
    }
    TEST_ASSERT(inverse_ok, "every non-zero element should have a multiplicative inverse");

    bool algebra_ok = true;
    for (unsigned a = 1; a < 40; a++) {
        for (unsigned b = 1; b < 40; b++) {
            uint8_t ab = gf8_mul((uint8_t)a, (uint8_t)b);
            uint8_t ba = gf8_mul((uint8_t)b, (uint8_t)a);
            if (ab != ba) {
                algebra_ok = false;
            }
        }
    }
    TEST_ASSERT(algebra_ok, "GF(2^8) multiplication should be commutative");
}

static void rs_roundtrip(uint8_t k, uint8_t n, const unsigned* drop, unsigned drop_count,
                         const char* label) {
    enum { LEN = 137 };
    uint8_t data[RS_MAX_N][LEN];
    uint8_t parity[RS_MAX_N][LEN];
    uint8_t blocks[RS_MAX_N][LEN];

    const uint8_t* data_ptrs[RS_MAX_N];
    uint8_t* parity_ptrs[RS_MAX_N];
    uint8_t* block_ptrs[RS_MAX_N];

    for (unsigned i = 0; i < k; i++) {
        for (unsigned j = 0; j < LEN; j++) {
            data[i][j] = (uint8_t)rng_next();
        }
        data_ptrs[i] = data[i];
    }
    for (unsigned j = 0; j < (unsigned)(n - k); j++) {
        parity_ptrs[j] = parity[j];
    }

    status_t st = rs_encode(k, n, data_ptrs, parity_ptrs, LEN);
    TEST_ASSERT(st == SUCCESS, label);

    uint8_t parity2[RS_MAX_N][LEN];
    uint8_t* parity2_ptrs[RS_MAX_N];
    for (unsigned j = 0; j < (unsigned)(n - k); j++) {
        parity2_ptrs[j] = parity2[j];
    }
    (void)rs_encode(k, n, data_ptrs, parity2_ptrs, LEN);
    bool deterministic = true;
    for (unsigned j = 0; j < (unsigned)(n - k); j++) {
        if (memcmp(parity[j], parity2[j], LEN) != 0) {
            deterministic = false;
        }
    }
    TEST_ASSERT(deterministic, "RS encoding should be deterministic");

    bool present[RS_MAX_N];
    for (unsigned c = 0; c < n; c++) {
        if (c < k) {
            memcpy(blocks[c], data[c], LEN);
        } else {
            memcpy(blocks[c], parity[c - k], LEN);
        }
        block_ptrs[c] = blocks[c];
        present[c] = true;
    }
    for (unsigned d = 0; d < drop_count; d++) {
        unsigned idx = drop[d];
        present[idx] = false;
        memset(blocks[idx], 0xAA, LEN);
    }

    st = rs_decode(k, n, block_ptrs, present, LEN);
    TEST_ASSERT(st == SUCCESS, "RS erasure decoding should succeed");

    bool recovered = true;
    for (unsigned c = 0; c < n; c++) {
        if (c < k) {
            if (memcmp(blocks[c], data[c], LEN) != 0) {
                recovered = false;
            }
        } else if (memcmp(blocks[c], parity[c - k], LEN) != 0) {
            recovered = false;
        }
    }
    TEST_ASSERT(recovered, "every erased block should be reconstructed exactly");
}

static void test_rs(void) {
    printf("\nRunning Reed-Solomon FEC tests...\n");

    const unsigned drop_light[] = { 2u, 5u };
    rs_roundtrip(8u, 10u, drop_light, 2u, "RS(10,8) encoding should succeed");

    const unsigned drop_all_data[] = { 0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u };
    rs_roundtrip(8u, 16u, drop_all_data, 8u,
                 "RS(16,8) encoding should succeed and recover all data blocks");

    const unsigned drop_all_parity[] = { 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u };
    rs_roundtrip(8u, 16u, drop_all_parity, 8u,
                 "RS(16,8) should tolerate losing all parity blocks");

    const uint8_t* dp[8] = { 0 };
    uint8_t* pp[8] = { 0 };
    TEST_ASSERT(rs_encode(0u, 10u, dp, pp, 8u) == ERROR_INVALID,
                "k=0 should be rejected");
    TEST_ASSERT(rs_encode(8u, 8u, dp, pp, 8u) == ERROR_INVALID,
                "n <= k should be rejected");
    TEST_ASSERT(rs_encode(8u, (uint8_t)(RS_MAX_N + 1u), dp, pp, 8u)
                    == ERROR_INVALID,
                "n > RS_MAX_N should be rejected");

    enum { LEN = 16 };
    uint8_t blocks[16][LEN];
    uint8_t* bp[16];
    bool present[16];
    for (unsigned c = 0; c < 16u; c++) {
        bp[c] = blocks[c];
        present[c] = true;
    }
    for (unsigned c = 0; c < 9u; c++) {
        present[c] = false;
    }
    TEST_ASSERT(rs_decode(8u, 16u, bp, present, LEN) == ERROR_CORRUPT,
                "decoding with more erasures than parity should fail cleanly");
}

static void test_caps(void) {
    printf("\nRunning hardware capability tests...\n");

    const hw_caps_t* caps = hw_caps();
    TEST_ASSERT(caps != NULL, "capability descriptor should never be NULL");
    TEST_ASSERT(caps->crc32c_backend != NULL, "CRC backend name should be set");
    TEST_ASSERT(caps->fec_backend != NULL, "FEC backend name should be set");
    TEST_ASSERT(strcmp(caps->crc32c_backend, "slice-by-8") == 0 || caps->crc32c_hw,
                "a software or hardware CRC backend should be reported");

    printf("  CPU      : %s%s%s\n",
           caps->cpu_vendor, caps->cpu_brand[0] ? " / " : "", caps->cpu_brand);
    printf("  family=%u model=%u stepping=%u\n",
           caps->cpu_family, caps->cpu_model, caps->cpu_stepping);
    printf("  ISA      : sse4.2=%d pclmul=%d avx2=%d avx512f=%d avx512vl=%d "
           "vpclmul=%d gfni=%d vaes=%d bmi2=%d adx=%d\n",
           (int)caps->isa_sse42, (int)caps->isa_pclmul, (int)caps->isa_avx2,
           (int)caps->isa_avx512f, (int)caps->isa_avx512vl, (int)caps->isa_vpclmul,
           (int)caps->isa_gfni, (int)caps->isa_vaes, (int)caps->isa_bmi2,
           (int)caps->isa_adx);
    printf("  CRC      : %s  FEC: %s\n", caps->crc32c_backend, caps->fec_backend);

    hw_caps_t per_if;
    status_t st = hw_caps_for_interface("lo", &per_if);
    TEST_ASSERT(st == SUCCESS || st == ERROR_NOTSUP ||
                st == ERROR_IO,
                "interface capability probe should fail gracefully");
    TEST_ASSERT(hw_caps_for_interface(NULL, &per_if) == ERROR_INVALID,
                "probe(NULL) should be rejected");
    TEST_ASSERT(hw_caps_for_interface("lo", NULL) == ERROR_INVALID,
                "probe(..., NULL) should be rejected");
}

static void test_crc_backends(void) {
    printf("\nRunning CRC-32C backend tests...\n");

    static const char* names[] = { "sse4.2-x4", "avx2-sw16", "sw16",
                                   "armv8-crc", "neon-sw16", "slice-by-8" };
    const char* active = crc32c_active_backend();
    printf("  backend activo: %s\n", active);
    TEST_ASSERT(active != NULL, "the active backend should be reported");

    const char* failing = NULL;
    uint32_t failures = crc32c_selftest(&failing);
    if (failures != 0u) {
        printf("  primer backend que falla: %s\n", failing ? failing : "?");
    }
    TEST_ASSERT(failures == 0u, "every detected CRC backend should match the reference");

    uint8_t buf[2048];
    for (size_t i = 0; i < sizeof(buf); i++) {
        buf[i] = (uint8_t)rng_next();
    }

    uint32_t tested = 0u;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (crc32c_force_backend(names[i]) != SUCCESS) {
            continue;
        }
        tested++;
        bool ok = true;
        for (size_t len = 0; len <= sizeof(buf) && ok; len++) {
            const uint32_t seeds[3] = { 0u, 0xFFFFFFFFu, 0xA5A5A5A5u };
            for (unsigned s = 0; s < 3u; s++) {
                if (crc32c_raw(seeds[s], buf, len)
                        != crc32c_sw_raw(seeds[s], buf, len)) {
                    ok = false;
                    printf("  %s falla con len=%zu seed=%08x\n", names[i], len, seeds[s]);
                    break;
                }
            }
        }
        char msg[96];
        (void)snprintf(msg, sizeof(msg), "backend '%s' should match the software reference", names[i]);
        TEST_ASSERT(ok, msg);
    }
    TEST_ASSERT(tested >= 1u, "at least one CRC backend should be available");

    TEST_ASSERT(crc32c_force_backend(active) == SUCCESS,
                "the original backend should be restored");
    TEST_ASSERT(crc32c_force_backend("no-existe") == ERROR_NOTSUP,
                "an unknown backend should be rejected");
}

static void test_crc32_backends(void) {
    printf("\nRunning CRC-32/IEEE backend tests...\n");

    static const char* names[] = { "pclmul", "vpclmul", "avx2-sw16", "sw16",
                                   "armv8-crc", "pmull", "neon-sw16", "slice-by-8" };
    const char* active = crc32_active_backend();
    printf("  backend activo: %s\n", active);
    TEST_ASSERT(active != NULL, "the active CRC-32/IEEE backend should be reported");

    const char* failing = NULL;
    uint32_t failures = crc32_selftest(&failing);
    if (failures != 0u) {
        printf("  primer backend que falla: %s\n", failing ? failing : "?");
    }
    TEST_ASSERT(failures == 0u, "every detected CRC-32/IEEE backend should match the reference");

    uint8_t buf[2048];
    for (size_t i = 0; i < sizeof(buf); i++) {
        buf[i] = (uint8_t)rng_next();
    }

    uint32_t tested = 0u;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (crc32_force_backend(names[i]) != SUCCESS) {
            continue;
        }
        tested++;
        bool ok = true;
        for (size_t len = 0; len <= sizeof(buf) && ok; len++) {
            const uint32_t seeds[3] = { 0u, 0xFFFFFFFFu, 0xA5A5A5A5u };
            for (unsigned s = 0; s < 3u; s++) {
                if (crc32_raw(seeds[s], buf, len)
                        != crc32_sw_raw(seeds[s], buf, len)) {
                    ok = false;
                    printf("  %s falla con len=%zu seed=%08x\n", names[i], len, seeds[s]);
                    break;
                }
            }
        }
        char msg[96];
        (void)snprintf(msg, sizeof(msg), "backend '%s' should match the software reference", names[i]);
        TEST_ASSERT(ok, msg);
    }
    TEST_ASSERT(tested >= 1u, "at least one CRC-32/IEEE backend should be available");

    TEST_ASSERT(crc32_force_backend(active) == SUCCESS,
                "the original backend should be restored");
    TEST_ASSERT(crc32_force_backend("no-existe") == ERROR_NOTSUP,
                "an unknown backend should be rejected");
}

/*
 * TEST DE CROSSOVER CRC-32/IEEE (CRC de la PDU EtherTux).
 *
 * La HAL elige entre DOS rutas bit-exactas según la longitud: una corta
 * (cabecera EtherTux de 26 B, p. ej. slice-by-8) y una grande (MTU, p. ej.
 * pclmul), con el umbral medido y congelado en hwaccel_init(). Este test
 * comprueba que:
 *   1. el umbral reportado es coherente (cabeza de 26 B en la ruta corta, sin
 *      superar la MTU Ethernet),
 *   2. el resultado NO depende de la ruta: barrido bit-exacto alrededor del
 *      umbral y en todo el rango de MTU de EtherTux,
 *   3. crc32_force_backend() fija UNA ruta y desactiva el crossover
 *      (reproducibilidad), manteniéndose bit-exacto.
 *
 * Se ejecuta ANTES de test_crc32_backends(): éste fuerza un backend y deja el
 * crossover desactivado (no hay API de "re-armado"), por lo que es aquí donde
 * el dispatch por longitud está aún activo tal y como salió de init.
 */
static void test_crc32_crossover(void) {
    printf("\nRunning CRC-32/IEEE crossover dispatch tests...\n");

    const char* active = crc32_active_backend();
    const char* mid    = crc32_mid_backend();
    const char* small  = crc32_small_backend();
    const size_t t1 = crc32_crossover();
    const size_t t2 = crc32_crossover2();
    printf("  ruta grande=%s  ruta media=%s  ruta corta=%s  umbrales=%zu/%zu B\n",
           active ? active : "?", mid ? mid : "?", small ? small : "?", t1, t2);

    TEST_ASSERT(active != NULL && mid != NULL && small != NULL,
                "the three CRC routes should be reported");
    TEST_ASSERT(t1 == 0u || t1 > 26u,
                "the EtherTux header (26 B) must stay on the small route");
    TEST_ASSERT(t2 == 0u || t2 <= 1518u,
                "the crossover threshold should never exceed the Ethernet MTU");
    TEST_ASSERT(t1 == 0u || t2 == 0u || t2 > t1,
                "the two crossover thresholds must be strictly ordered");
    /* Coherencia de bandas: con despacho activo, cada banda difiere de la de
     * arriba (no se publica un umbral entre rutas idénticas). */
    if (t1 != 0u) {
        const char* above = (t2 != 0u) ? mid : active;
        TEST_ASSERT(strcmp(small, above) != 0,
                    "an active short band implies a distinct route above it");
    }
    if (t2 != 0u) {
        TEST_ASSERT(strcmp(mid, active) != 0,
                    "an active mid band implies a distinct large route");
    }

    static const uint32_t seeds[3] = { 0u, 0xFFFFFFFFu, 0xA5A5A5A5u };

    /* Cabeza EtherTux: 26 B con el campo del CRC a cero (forma encadenada). */
    uint8_t header[26];
    for (size_t i = 0; i < sizeof(header); i++) {
        header[i] = (uint8_t)rng_next();
    }
    bool head_ok = true;
    for (unsigned s = 0; s < 3u; s++) {
        if (crc32_raw(seeds[s], header, sizeof(header))
                != crc32_sw_raw(seeds[s], header, sizeof(header))) {
            head_ok = false;
        }
    }
    TEST_ASSERT(head_ok, "the 26-byte EtherTux header must be bit-exact on its route");

    uint8_t buf[1518];
    for (size_t i = 0; i < sizeof(buf); i++) {
        buf[i] = (uint8_t)rng_next();
    }

    /* Barrido corto 0..256 B: cruza el umbral medido (<48 B en este host). */
    bool exact = true;
    for (size_t len = 0; len <= 256u && exact; len++) {
        for (unsigned s = 0; s < 3u; s++) {
            if (crc32_raw(seeds[s], buf, len) != crc32_sw_raw(seeds[s], buf, len)) {
                printf("  mismatch en len=%zu seed=%08x\n", len, seeds[s]);
                exact = false;
                break;
            }
        }
    }
    TEST_ASSERT(exact, "short-range CRC-32/IEEE must be bit-exact across the crossover");

    /* Barrido de MTU EtherTux 1400..1518 B: todo en el régimen grande. */
    exact = true;
    for (size_t len = 1400u; len <= sizeof(buf) && exact; len++) {
        for (unsigned s = 0; s < 3u; s++) {
            if (crc32_raw(seeds[s], buf, len) != crc32_sw_raw(seeds[s], buf, len)) {
                printf("  mismatch en len=%zu seed=%08x\n", len, seeds[s]);
                exact = false;
                break;
            }
        }
    }
    TEST_ASSERT(exact, "MTU-range CRC-32/IEEE must be bit-exact across the crossover");

    /* (3) Forzar la ruta corta debe desactivar el crossover y seguir exacto. */
    bool forced_ok = false;
    if (small != NULL && crc32_force_backend(small) == SUCCESS) {
        forced_ok = (crc32_crossover() == 0u);
    }
    TEST_ASSERT(forced_ok, "forcing a backend should disable the crossover");

    bool forced_exact = true;
    for (size_t len = 0; len <= 256u && forced_exact; len++) {
        for (unsigned s = 0; s < 3u; s++) {
            if (crc32_raw(seeds[s], buf, len) != crc32_sw_raw(seeds[s], buf, len)) {
                forced_exact = false;
                break;
            }
        }
    }
    TEST_ASSERT(forced_exact, "the forced single route must remain bit-exact");

    /* Restaurar la ruta ganadora para el resto de la suite (crossover queda
     * desactivado: no existe API de re-armado; la bit-exactitud se conserva). */
    if (active != NULL) {
        TEST_ASSERT(crc32_force_backend(active) == SUCCESS,
                    "the measured backend should be restored");
    }
}

/*
 * TEST ANTI-CUELGUE: verifica que NINGUNA función de la HAL se bloquea
 * cuando falta hardware. Todos los casos deben completar en µs.
 *
 * En CI sin /dev/ptp*, sin /sys montado o sin CAP_NET_RAW, tx_hw_timestamp_ns
 * devuelve ERROR_NOTSUP inmediatamente.
 */
static void test_hw_timestamp(void) {
    printf("\nRunning hardware-timestamp anti-hang tests...\n");

    /* (1) tx_timestamp_ns NUNCA toca la red: 1000 llamadas seguidas. */
    uint64_t prev = tx_timestamp_ns();
    TEST_ASSERT(prev != 0u, "tx_timestamp_ns() should be non-zero");
    bool mono = true;
    for (int i = 0; i < 1000; i++) {
        uint64_t t = tx_timestamp_ns();
        if (t < prev) { mono = false; break; }
        prev = t;
    }
    TEST_ASSERT(mono, "tx_timestamp_ns() should be monotonic and non-blocking");

    /* (2) Interfaz "lo" sin PHC: ERROR_NOTSUP en µs, JAMÁS bloquea. */
    uint64_t hwts = 0xDEADBEEFCAFEBABEull;
    status_t st = tx_hw_timestamp_ns("lo", &hwts);
    TEST_ASSERT(st == ERROR_NOTSUP,
                "tx_hw_timestamp_ns('lo') should report ERROR_NOTSUP (no PHC)");
    TEST_ASSERT(hwts == 0u,
                "on failure tx_hw_timestamp_ns() should zero *out");

    /* (3) Interfaz inexistente: ERROR_INVALID inmediato. */
    st = tx_hw_timestamp_ns("nonexistent9999", &hwts);
    TEST_ASSERT(st == ERROR_INVALID,
                "tx_hw_timestamp_ns(missing) should report ERROR_INVALID");

    /* (4) ifname NULL: fallback monotónico, SUCCESS. */
    st = tx_hw_timestamp_ns(NULL, &hwts);
    TEST_ASSERT(st == SUCCESS && hwts != 0u,
                "tx_hw_timestamp_ns(NULL) should fall back to CLOCK_MONOTONIC");

    /* (5) out==NULL: prueba de existencia sin escribir. */
    st = tx_hw_timestamp_ns("lo", NULL);
    TEST_ASSERT(st == ERROR_NOTSUP || st == SUCCESS,
                "tx_hw_timestamp_ns('lo', NULL) should probe without writing");

    /* (6) hwaccel_has_hw_timestamp es O(µs) sobre "lo". */
    bool has = hwaccel_has_hw_timestamp("lo");
    TEST_ASSERT(has == false, "loopback should never report a PHC");

    /* (7) Interfaz USB nunca debe reportar PHC. */
    hw_caps_t caps;
    st = hw_caps_for_interface("lo", &caps);
    if (st == SUCCESS) {
        TEST_ASSERT(caps.phc == false, "loopback should never report a PHC");
        TEST_ASSERT(caps.is_usb_bus == false, "loopback is never on a USB bus");
    }
}

int main(void) {
    printf("libtuxwarp Hardware Acceleration Test Suite v%s\n", VERSION);
    printf("================================================\n");

    test_crc32_ieee();
    test_crc32_crossover();
    test_crc32_backends();
    test_crc32c();
    test_crc_backends();
    test_gf8();
    test_rs();
    test_caps();
    test_hw_timestamp();

    printf("\n================================================\n");
    printf("Tests: %d/%d passed\n", test_passed, test_count);
    return test_passed == test_count ? 0 : 1;
}