/*
 * test_tuxrtd.c — Validación del cliente del daemon `tuxrtd` en libtuxwarp.
 *
 * Comprueba, SIN requerir un daemon en ejecución ni privilegios:
 *   - el contrato del protocolo (magic, versión y tamaño FIJO del mensaje),
 *     que debe coincidir con TuxRT_Daemon/include/tuxrtd/tuxrtd_proto.h;
 *   - el estado seguro tras `init`,
 *   - la coherencia de `socket_path()`/`available()`,
 *   - que todas las operaciones con handle cerrado/parámetros inválidos
 *     devuelven un status_t negativo y NO abortan.
 *
 * No accede a sysfs/procfs ni al kernel: se ejecuta en microsegundos en CI.
 */
#include "platform/tuxrtd_client.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>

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

int main(void)
{
    /* --- Contrato del protocolo (paridad con el daemon) --- */
    TEST_ASSERT(TUXRTD_PROTO_MAGIC == 0x54585244u, "proto: magic 'TXRD'");
    TEST_ASSERT(TUXRTD_PROTO_VERSION_MAJOR == 0u && TUXRTD_PROTO_VERSION_MINOR == 2u,
                "proto: version 0.2");
    TEST_ASSERT(TUXRTD_MAX_CPUS == 128u, "proto: TUXRTD_MAX_CPUS == 128");
    TEST_ASSERT(TUXRTD_TEXT_LEN == 128u, "proto: TUXRTD_TEXT_LEN == 128");
    /* El mensaje es POD de tamaño fijo: 680 B (6*4 cabecera + 4+4+4+4 + 512 + 128). */
    TEST_ASSERT(sizeof(tuxrtd_msg_t) == 680u, "proto: sizeof(tuxrtd_msg_t) == 680");

    /* --- init deja un estado seguro --- */
    tuxwarp_tuxrtd_t h;
    tuxwarp_tuxrtd_init(&h);
    TEST_ASSERT(h.fd == -1, "init: fd == -1");
    TEST_ASSERT(h.session == 0u, "init: session == 0");
    TEST_ASSERT(h.profile == (uint32_t)TUXRTD_PROFILE_NONE, "init: profile NONE");
    TEST_ASSERT(h.state == (uint32_t)TUXRTD_STATE_OFF, "init: state OFF");
    tuxwarp_tuxrtd_init(NULL); /* no debe abortar */
    TEST_ASSERT(1, "init: NULL no aborta");

    /* --- Coherencia ruta/disponibilidad --- */
    const char* path = tuxwarp_tuxrtd_socket_path();
    int avail = tuxwarp_tuxrtd_available();
    TEST_ASSERT(avail == (path != NULL ? 1 : 0), "available: coherente con socket_path");

    /* --- Conectar a una ruta inexistente => error controlado --- */
    status_t st = tuxwarp_tuxrtd_connect(&h, "/nonexistent/tuxrtd-test.sock");
    TEST_ASSERT(st != SUCCESS, "connect(ruta inexistente): status negativo");
    TEST_ASSERT(h.fd == -1, "connect(fallo): handle sin descriptor");

    /* --- Operaciones con handle cerrado --- */
    TEST_ASSERT(tuxwarp_tuxrtd_acquire(NULL, 0u, NULL, NULL, 0u) == ERROR_INVALID,
                "acquire(NULL) => ERROR_INVALID");
    TEST_ASSERT(tuxwarp_tuxrtd_max_performance(NULL) == ERROR_INVALID,
                "max_performance(NULL) => ERROR_INVALID");
    TEST_ASSERT(tuxwarp_tuxrtd_restore_kernel(NULL) == ERROR_INVALID,
                "restore_kernel(NULL) => ERROR_INVALID");
    TEST_ASSERT(tuxwarp_tuxrtd_restore_kernel(&h) == ERROR_IO,
                "restore_kernel(cerrado) => ERROR_IO");
    TEST_ASSERT(tuxwarp_tuxrtd_max_performance(&h) == ERROR_IO,
                "max_performance(cerrado) => ERROR_IO");

    tuxwarp_tuxrtd_status_t snapshot;
    TEST_ASSERT(tuxwarp_tuxrtd_status(&h, &snapshot) == ERROR_IO,
                "status(cerrado) => ERROR_IO");
    TEST_ASSERT(tuxwarp_tuxrtd_status(&h, NULL) == ERROR_INVALID,
                "status(out=NULL) => ERROR_INVALID");
    TEST_ASSERT(tuxwarp_tuxrtd_status(NULL, &snapshot) == ERROR_INVALID,
                "status(h=NULL) => ERROR_INVALID");

    /* --- Validación de parámetros de acquire --- */
    uint32_t cpus[1] = { 0u };
    TEST_ASSERT(tuxwarp_tuxrtd_acquire(&h, 1u, NULL, NULL, 1u) == ERROR_INVALID,
                "acquire(cpus=NULL, n>0) => ERROR_INVALID");
    TEST_ASSERT(tuxwarp_tuxrtd_acquire(&h, 1u, NULL, cpus,
                                       (uint32_t)TUXRTD_MAX_CPUS + 1u)
                    == ERROR_INVALID,
                "acquire(n_cpus>MAX) => ERROR_INVALID");

    /* --- v0.2: broker de núcleos con handle cerrado --- */
    tuxwarp_tuxrtd_free_cores_t free_cores;
    TEST_ASSERT(tuxwarp_tuxrtd_query(&h, &free_cores) == ERROR_IO,
                "query(cerrado) => ERROR_IO");
    TEST_ASSERT(tuxwarp_tuxrtd_query(&h, NULL) == ERROR_INVALID,
                "query(out=NULL) => ERROR_INVALID");
    TEST_ASSERT(tuxwarp_tuxrtd_query(NULL, &free_cores) == ERROR_INVALID,
                "query(h=NULL) => ERROR_INVALID");

    tuxwarp_tuxrtd_core_info_t core_info;
    TEST_ASSERT(tuxwarp_tuxrtd_core_info(&h, 0u, &core_info) == ERROR_IO,
                "core_info(cerrado) => ERROR_IO");
    TEST_ASSERT(tuxwarp_tuxrtd_core_info(&h, 0u, NULL) == ERROR_INVALID,
                "core_info(out=NULL) => ERROR_INVALID");
    TEST_ASSERT(tuxwarp_tuxrtd_core_info(NULL, 0u, &core_info) == ERROR_INVALID,
                "core_info(h=NULL) => ERROR_INVALID");

    /* --- strerror cubre los códigos clave --- */
    TEST_ASSERT(strcmp(tuxwarp_tuxrtd_strerror((int32_t)TUXRTD_OK), "ok") == 0,
                "strerror(OK) == 'ok'");
    TEST_ASSERT(tuxwarp_tuxrtd_strerror((int32_t)TUXRTD_E_IO) != NULL,
                "strerror(E_IO) != NULL");
    TEST_ASSERT(tuxwarp_tuxrtd_strerror(9999) != NULL,
                "strerror(desconocido) != NULL");

    /* --- desconectar es idempotente y seguro --- */
    tuxwarp_tuxrtd_disconnect(&h);
    tuxwarp_tuxrtd_disconnect(&h);
    tuxwarp_tuxrtd_disconnect(NULL);
    TEST_ASSERT(h.fd == -1, "disconnect: handle re-inicializado");

    printf("\ntest_tuxrtd: %d/%d OK\n", test_passed, test_count);
    return (test_passed == test_count) ? 0 : 1;
}
