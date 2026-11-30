/*
 * test_proto.c — Pruebas del contrato binario del protocolo tuxrtd.
 *
 * Verifica que el mensaje POD mantiene su tamaño y disposición (ABI estable
 * entre el daemon y los clientes, p. ej. libtuxwarp), la inicialización, la
 * validación de cabecera y el copiado seguro de texto.
 *
 * Sin dependencias externas: un contador de fallos y macros CHECK. Devuelve 0
 * si todo pasa, 1 si algo falla (código de salida interpretable por CTest).
 */
#define _POSIX_C_SOURCE 200809L

#include "tuxrtd/tuxrtd_proto.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int g_fails = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            (void)fprintf(stderr, "FALLO %s:%d: %s\n", __FILE__, __LINE__, \
                          #cond);                                        \
            g_fails++;                                                   \
        }                                                                \
    } while (0)

int main(void)
{
    /* --- Tamaño ABI fijo: cualquier cambio exige subir la versión. --- */
    CHECK(sizeof(tuxrtd_msg_t) == 680u);
    CHECK(TUXRTD_PROTO_MAGIC == 0x54585244u);
    CHECK(TUXRTD_PROTO_VERSION == 1u);

    /* --- Inicialización --- */
    tuxrtd_msg_t m;
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_CMD_ACQUIRE);
    CHECK(m.magic == TUXRTD_PROTO_MAGIC);
    CHECK(m.version == (uint16_t)TUXRTD_PROTO_VERSION);
    CHECK(m.cmd == (uint16_t)TUXRTD_CMD_ACQUIRE);
    CHECK(m.seq == 0u);
    CHECK(m.status == (int32_t)TUXRTD_OK);
    CHECK(m.profile == (uint32_t)TUXRTD_PROFILE_NONE);
    CHECK(m.session == 0u);
    CHECK(m.flags == TUXRTD_FLAG_NONE);
    CHECK(m.pid == 0);
    CHECK(m.state == (uint32_t)TUXRTD_STATE_OFF);
    CHECK(m.n_cpus == 0u);
    CHECK(m.text[0] == '\0');
    for (uint32_t i = 0u; i < (uint32_t)TUXRTD_MAX_CPUS; i++) {
        if (m.cpus[i] != 0u) {
            CHECK(0);
            break;
        }
    }

    /* --- Validación de cabecera --- */
    CHECK(tuxrtd_msg_valid(&m) == 1);

    tuxrtd_msg_t bad = m;
    bad.magic = 0u;
    CHECK(tuxrtd_msg_valid(&bad) == 0);

    bad = m;
    bad.version = (uint16_t)(TUXRTD_PROTO_VERSION + 1u);
    CHECK(tuxrtd_msg_valid(&bad) == 0);

    bad = m;
    bad.n_cpus = (uint32_t)TUXRTD_MAX_CPUS + 1u;
    CHECK(tuxrtd_msg_valid(&bad) == 0);

    bad = m;
    bad.n_cpus = (uint32_t)TUXRTD_MAX_CPUS;
    CHECK(tuxrtd_msg_valid(&bad) == 1);

    /* --- Robustez ante punteros nulos (no debe abortar) --- */
    tuxrtd_msg_init(NULL, (uint16_t)TUXRTD_CMD_HELLO);
    CHECK(tuxrtd_msg_valid(NULL) == 0);
    tuxrtd_msg_set_text(NULL, "x");

    /* --- Copiado de texto con truncado y terminación NUL --- */
    tuxrtd_msg_init(&m, (uint16_t)TUXRTD_RSP_OK);
    tuxrtd_msg_set_text(&m, "hola");
    CHECK(strcmp(m.text, "hola") == 0);
    CHECK(m.text[4] == '\0');

    /* Cadena de longitud >= TEXT_LEN: se trunca a TEXT_LEN-1 y termina en NUL. */
    char big[TUXRTD_TEXT_LEN * 2];
    for (size_t i = 0u; i < sizeof big - 1u; i++) {
        big[i] = 'A';
    }
    big[sizeof big - 1u] = '\0';
    tuxrtd_msg_set_text(&m, big);
    CHECK(m.text[TUXRTD_TEXT_LEN - 1u] == '\0');
    CHECK(strlen(m.text) == (size_t)(TUXRTD_TEXT_LEN - 1u));

    /* Texto NULL deja la cadena vacía. */
    tuxrtd_msg_set_text(&m, NULL);
    CHECK(m.text[0] == '\0');

    if (g_fails == 0) {
        (void)printf("test_proto: OK\n");
    }
    return (g_fails == 0) ? 0 : 1;
}
