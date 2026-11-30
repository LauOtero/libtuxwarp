/*
 * tuxrt.h — Puente de eventos genérico de libtuxwarp.
 *
 * libtuxwarp es una biblioteca autocontenida: no enlaza ni conoce ninguna
 * librería core externa. Este encabezado declara un puente GENÉRICO (sink
 * desacoplado): libtuxwarp produce eventos y los reenvía al `sink` que el
 * consumidor conecte, sin acoplarse a ningún símbolo de terceros.
 *
 * El consumidor decide libremente el destino de los eventos; el único contrato
 * es el puntero a función `event_sink_fn`.
 */
#ifndef TUXWARP_H
#define TUXWARP_H

#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stddef.h>

#include "libtuxwarp/libtuxwarp.h"
#include "concurrency/obs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Sink genérico: devuelve 0 si consume el evento, distinto de 0 si lo rechaza. */
typedef int (*event_sink_fn)(const event_t* event, void* user);

typedef struct {
    handle_t        handle;
    event_sink_fn   sink;
    void*                     user;
    counters_t      counters;
    trace_t         trace;
    _Atomic bool              attached;
} bridge_t;

/* Conecta un handle de libtuxwarp con un sink de destino. */
API status_t bridge_attach(bridge_t* bridge,
                                                         handle_t handle,
                                                         event_sink_fn sink,
                                                         void* user);

API status_t bridge_detach(bridge_t* bridge);

/* Drena hasta `max_events` eventos del handle y los reenvía al sink.
 * `timeout_us` se aplica a la primera lectura (0 = no bloqueante).
 * Devuelve el nº de eventos reenviados con éxito. */
API uint64_t bridge_pump(bridge_t* bridge,
                                             uint32_t max_events,
                                             uint32_t timeout_us);

API const counters_t* bridge_counters(const bridge_t* bridge);

/* Descripción textual del espacio de nombres propio de libtuxwarp. */
API const char* tuxwarp_namespace_info(void);

#ifdef __cplusplus
}
#endif

#endif /* TUXWARP_H */
