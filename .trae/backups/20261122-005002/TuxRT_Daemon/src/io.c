/*
 * io.c — Lectura/escritura de mensajes completos sobre socket de dominio Unix.
 *
 * Framing implícito por tamaño fijo. Los bucles están acotados por `len` y
 * manejan EINTR; no hay asignación ni recursión. WCET: O(len) escrituras como
 * máximo, len = sizeof(tuxrtd_msg_t).
 */
#define _POSIX_C_SOURCE 200809L

#include "io.h"

#include <errno.h>
#include <stddef.h>
#include <unistd.h>

static int write_all(int fd, const void* buf, size_t len)
{
    const unsigned char* p = (const unsigned char*)buf;
    size_t off = 0u;

    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int read_all(int fd, void* buf, size_t len, int* eof)
{
    unsigned char* p = (unsigned char*)buf;
    size_t off = 0u;

    *eof = 0;
    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            /* Cierre limpio solo si no se leyó nada del mensaje. */
            if (off == 0u) {
                *eof = 1;
                return 0;
            }
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

int tuxrtd_io_send(int fd, const tuxrtd_msg_t* m)
{
    if (fd < 0 || m == NULL) {
        return -1;
    }
    return write_all(fd, m, sizeof(tuxrtd_msg_t));
}

int tuxrtd_io_recv(int fd, tuxrtd_msg_t* m, int* eof)
{
    int local_eof = 0;
    if (fd < 0 || m == NULL) {
        return -1;
    }
    if (eof == NULL) {
        eof = &local_eof;
    }
    return read_all(fd, m, sizeof(tuxrtd_msg_t), eof);
}
