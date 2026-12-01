#ifndef RING_H
#define RING_H

#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>

#include "api/abi.h"

#define RING_CAPACITY 4096

/* Declaración forward de simd_memcpy - definida en simd/simd.h */
API void simd_memcpy(void* __restrict__ dst, const void* __restrict__ src, size_t size);
#define RING_MASK (RING_CAPACITY - 1)

/*
 * Ring SPSC lock-free de verdad.
 *
 * Corrección respecto a la versión anterior: se elimina el contador compartido
 * `count` (dos `fetch_add`/`fetch_sub` por operación sobre la MISMA línea de
 * caché). Productor y consumidor solo escriben su propio índice:
 *
 *   - el productor escribe `head` y lee `tail` (cached para no rebotar la línea),
 *   - el consumidor escribe `tail` y lee `head`.
 *
 * No hay ningún RMW atómico ni línea compartida escrita por ambos lados, que es
 * la propiedad que hace que un SPSC escale a decenas de millones de ops/s.
 */
#if defined(__x86_64__) || defined(__i386__)
  #include <emmintrin.h>
  #define ring_prefetch(p) _mm_prefetch((const char*)(p), _MM_HINT_T0)
#elif defined(__aarch64__)
  #define ring_prefetch(p) __builtin_prefetch((p), 1, 3)
#else
  #define ring_prefetch(p) ((void)(p))
#endif

typedef struct ring {
    _Alignas(CACHELINE) _Atomic uint32_t head;   /* solo productor */
    _Alignas(CACHELINE) _Atomic uint32_t tail;   /* solo consumidor */
    _Alignas(CACHELINE) void* buffer[RING_CAPACITY];
} ring_t;

static inline void ring_init(ring_t* ring) {
    atomic_init(&ring->head, 0);
    atomic_init(&ring->tail, 0);
    for (int i = 0; i < RING_CAPACITY; i++) {
        ring->buffer[i] = NULL;
    }
}

static inline bool ring_push(ring_t* ring, void* item) {
    const uint32_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    const uint32_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);

    if ((uint32_t)(head - tail) >= RING_CAPACITY) {
        return false;   /* llena */
    }

    ring_prefetch(&ring->buffer[(head + 1u) & RING_MASK]);
    ring->buffer[head & RING_MASK] = item;
    atomic_store_explicit(&ring->head, head + 1u, memory_order_release);
    return true;
}

static inline void* ring_pop(ring_t* ring) {
    const uint32_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    const uint32_t head = atomic_load_explicit(&ring->head, memory_order_acquire);

    if (tail == head) {
        return NULL;    /* vacío */
    }

    ring_prefetch(&ring->buffer[(tail + 1u) & RING_MASK]);
    void* item = ring->buffer[tail & RING_MASK];
    atomic_store_explicit(&ring->tail, tail + 1u, memory_order_release);
    return item;
}

/*
 * Variantes por lotes (SPSC). Amortizan el coste del `release` y del `acquire`
 * sobre una única línea de control: se reserva el hueco, se copian N punteros y
 * se publica el avance con UN solo store-release (en lugar de uno por elemento).
 *
 * Efecto: reduce los fences por elemento y el rebote de la línea `head`/`tail`,
 * elevando el throughput en productores/consumidores que ya vienen con lotes
 * (típico en RX/TX de NIC y en drenaje de colas temporizadas).
 *
 * Precondiciones (igual que el SPSC base):
 *   - `ring_push_batch` lo invoca UN ÚNICO productor.
 *   - `ring_pop_batch`  lo invoca UN ÚNICO consumidor.
 *   - `items`/`out` apuntan a al menos `n`/`max` elementos (no NULL).
 *
 * WCET: O(k) con k <= capacidad, un solo store-release; sin bucles ilimitados.
 */

/* Empuja hasta `n` punteros. Devuelve cuántos se aceptaron (0 si lleno). */
static inline uint32_t ring_push_batch(ring_t* ring, void* const* items, uint32_t n) {
    if (items == NULL || n == 0u) {
        return 0u;
    }
    const uint32_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    const uint32_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    const uint32_t used = head - tail;
    const uint32_t free_slots = (uint32_t)RING_CAPACITY - used;
    const uint32_t k = (n < free_slots) ? n : free_slots;

    if (k > 0u) {
        ring_prefetch(&ring->buffer[(head + 1u) & RING_MASK]);
    }
    for (uint32_t i = 0u; i < k; i++) {
        ring->buffer[(head + i) & RING_MASK] = items[i];
    }
    if (k > 0u) {
        atomic_store_explicit(&ring->head, head + k, memory_order_release);
    }
    return k;
}

/* Extrae hasta `max` punteros en `out`. Devuelve cuántos se extrajeron. */
static inline uint32_t ring_pop_batch(ring_t* ring, void** out, uint32_t max) {
    if (out == NULL || max == 0u) {
        return 0u;
    }
    const uint32_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    const uint32_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    const uint32_t avail = head - tail;
    const uint32_t k = (max < avail) ? max : avail;

    if (k > 0u) {
        ring_prefetch(&ring->buffer[(tail + 1u) & RING_MASK]);
    }
    for (uint32_t i = 0u; i < k; i++) {
        out[i] = ring->buffer[(tail + i) & RING_MASK];
    }
    if (k > 0u) {
        atomic_store_explicit(&ring->tail, tail + k, memory_order_release);
    }
    return k;
}

/* Instantánea aproximada (los índices avanzan por separado). */
static inline uint32_t ring_count(ring_t* ring) {
    const uint32_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    const uint32_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    return head - tail;
}

static inline bool ring_is_empty(ring_t* ring) {
    return atomic_load_explicit(&ring->head, memory_order_acquire) ==
           atomic_load_explicit(&ring->tail, memory_order_acquire);
}

static inline bool ring_is_full(ring_t* ring) {
    const uint32_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    const uint32_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    return (uint32_t)(head - tail) >= RING_CAPACITY;
}

/* Copia `count` bytes usando SIMD dispatch (simd_memcpy). Devuelve SUCCESS o
 * ERROR_FULL si no caben todos los bytes en el búfer. Requiere que el productor
 * haya reservado el espacio mediante ring_push_data_batch antes. */
 static inline status_t ring_push_data_batch(ring_t* ring, const void* data, uint32_t count) {
    if (data == NULL || count == 0u) return SUCCESS;
    const uint32_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    const uint32_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    const uint32_t used = head - tail;
    const uint32_t free_slots = (uint32_t)RING_CAPACITY - used;
    /* Cada evento ocupa al menos 1 byte, pero realísticamente sizeof(event_t) */
    const uint32_t min_event_size = (uint32_t)sizeof(event_t);
    const uint32_t k = (count < free_slots * min_event_size) ? count : free_slots * min_event_size;

    if (k > 0u) {
        /* Usar simd_memcpy para copiar los datos de una sola vez */
        simd_memcpy(&ring->buffer[head & RING_MASK], data, k);
        atomic_store_explicit(&ring->head, head + (k / min_event_size), memory_order_release);
    }
    return (k == count) ? SUCCESS : ERROR_FULL;
}

/* Extrae `count` bytes usando SIMD dispatch (simd_memcpy). Copia desde el
 * buffer del ring al destino. */
 static inline status_t ring_pop_data_batch(ring_t* ring, void* data, uint32_t count) {
    if (data == NULL || count == 0u) return SUCCESS;
    const uint32_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    const uint32_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    const uint32_t avail = head - tail;
    /* Cada evento ocupa al menos 1 byte, pero realísticamente sizeof(event_t) */
    const uint32_t min_event_size = (uint32_t)sizeof(event_t);
    const uint32_t k = (count < avail * min_event_size) ? count : avail * min_event_size;

    if (k > 0u) {
        /* Usar simd_memcpy para copiar los datos de una sola vez */
        simd_memcpy(data, &ring->buffer[tail & RING_MASK], k);
        atomic_store_explicit(&ring->tail, tail + (k / min_event_size), memory_order_release);
    }
    return (k == count) ? SUCCESS : ERROR_FULL;
}

#endif
