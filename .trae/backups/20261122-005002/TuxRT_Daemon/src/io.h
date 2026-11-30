/*
 * io.h — Transporte de mensajes del protocolo sobre socket de dominio Unix.
 *
 * SOCK_STREAM no preserva fronteras de mensaje; como el mensaje del protocolo
 * tiene tamaño FIJO, el *framing* se resuelve leyendo/escribiendo exactamente
 * sizeof(tuxrtd_msg_t) bytes. Los bucles manejan EINTR y escrituras parciales
 * sin asignación ni recursión.
 */
#ifndef TUXRTD_IO_H
#define TUXRTD_IO_H

#include "tuxrtd/tuxrtd_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Envía un mensaje completo. Devuelve 0 si envió sizeof(tuxrtd_msg_t) bytes,
 * -1 en error (o si el peer cerró). */
int tuxrtd_io_send(int fd, const tuxrtd_msg_t* m);

/* Recibe un mensaje completo. Devuelve 0 si leyó sizeof(tuxrtd_msg_t) bytes,
 * 0 con *eof=1 si el peer cerró limpiamente antes de un mensaje completo,
 * y -1 en error. */
int tuxrtd_io_recv(int fd, tuxrtd_msg_t* m, int* eof);

#ifdef __cplusplus
}
#endif

#endif /* TUXRTD_IO_H */
