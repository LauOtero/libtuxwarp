#ifndef MPMC_H
#define MPMC_H

/*
 * mpmc.h — Cola MPMC acotada y pre-asignada (algoritmo de D. Vyukov).
 *
 * I+D+i (determinismo + resiliencia absoluta):
 *   - CERO asignación dinámica: todas las celdas viven dentro del propio
 *     `mpmc_queue_t` (almacenamiento embebido, tamaño fijo en compilación).
 *     Se elimina el `malloc`/`free` por operación de la variante Michael-Scott.
 *   - Sin ABA: no se reciclan nodos por puntero; se usan índices monótonos y
 *     una `sequence` por celda (memory_order acquire/release explícito).
 *   - Camino caliente (push/pop) sin bloqueos ni reservas: solo CAS.
 *   - `mpmc_queue_t` queda alineado a línea de caché; `enqueue_pos` y
 *     `dequeue_pos` residen en líneas distintas para evitar falso compartido.
 *
 * WCET: push/pop son O(1) con un CAS amortizado; el bucle de reintento es
 * lock-free (progreso global garantizado) pero no está acotado en el peor caso
 * bajo contención extrema. Para WCET duro, dimensionar `MPMC_CAPACITY` para que
 * la ocupación permanezca muy por debajo de la capacidad y el CAS rara vez
 * reintente. `mpmc_init`/`mpmc_destroy` son O(MPMC_CAPACITY) y deben ejecutarse
 * SOLO en la fase de arranque/parada (fuera del camino de tiempo real).
 *
 * NOTA sobre memoria dinámica: este header NO incluye <stdlib.h> ni reserva
 * heap en ningún punto; el buffer es parte del objeto.
 */
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

/* Capacidad por defecto (potencia de dos). Ajustar por instancia si se requiere
 * más profundidad; al estar embebida, define el tamaño de `mpmc_queue_t`. */
#ifndef MPMC_CAPACITY
#define MPMC_CAPACITY 1024u
#endif

/* La capacidad debe ser potencia de dos para indexar con máscara (sin `idiv`). */
#if (MPMC_CAPACITY & (MPMC_CAPACITY - 1u)) != 0u
#error "MPMC_CAPACITY debe ser una potencia de dos"
#endif

#define MPMC_MASK (MPMC_CAPACITY - 1u)

typedef struct {
    _Alignas(64) _Atomic uint64_t sequence; /* secuencia monótona por celda */
    void* data;
} mpmc_cell_t;

typedef struct mpmc_queue {
    _Alignas(64) _Atomic uint64_t enqueue_pos; /* solo productores */
    _Alignas(64) _Atomic uint64_t dequeue_pos; /* solo consumidores */
    _Alignas(64) mpmc_cell_t cells[MPMC_CAPACITY];
} mpmc_queue_t;

/* Inicializa la cola (O(MPMC_CAPACITY)). Solo en fase de arranque.
 * Deja la cola vacía: mpmc_count() == 0. */
static inline void mpmc_init(mpmc_queue_t* queue) {
    if (!queue) {
        return;
    }
    memset(queue, 0, sizeof(*queue));
    atomic_init(&queue->enqueue_pos, 0);
    atomic_init(&queue->dequeue_pos, 0);
    for (uint64_t i = 0; i < (uint64_t)MPMC_CAPACITY; i++) {
        atomic_init(&queue->cells[i].sequence, i);
        queue->cells[i].data = NULL;
    }
}

/* Libera la cola. No hay memoria dinámica que devolver; se reinicia el estado
 * de forma determinista para permitir reutilización segura. O(MPMC_CAPACITY). */
static inline void mpmc_destroy(mpmc_queue_t* queue) {
    if (!queue) {
        return;
    }
    for (uint64_t i = 0; i < (uint64_t)MPMC_CAPACITY; i++) {
        atomic_store_explicit(&queue->cells[i].sequence, i, memory_order_relaxed);
        queue->cells[i].data = NULL;
    }
    atomic_store_explicit(&queue->enqueue_pos, 0, memory_order_relaxed);
    atomic_store_explicit(&queue->dequeue_pos, 0, memory_order_relaxed);
}

/* Empuja un elemento (lock-free). Devuelve false si la cola está llena. */
static inline bool mpmc_push(mpmc_queue_t* queue, void* data) {
    if (!queue) {
        return false;
    }
    mpmc_cell_t* cell;
    uint64_t pos = atomic_load_explicit(&queue->enqueue_pos, memory_order_relaxed);

    for (;;) {
        cell = &queue->cells[pos & MPMC_MASK];
        uint64_t seq = atomic_load_explicit(&cell->sequence, memory_order_acquire);
        int64_t dif = (int64_t)seq - (int64_t)pos;
        if (dif == 0) {
            if (atomic_compare_exchange_weak_explicit(&queue->enqueue_pos, &pos, pos + 1,
                                                      memory_order_relaxed,
                                                      memory_order_relaxed)) {
                break;
            }
        } else if (dif < 0) {
            return false; /* llena */
        } else {
            pos = atomic_load_explicit(&queue->enqueue_pos, memory_order_relaxed);
        }
    }

    cell->data = data;
    atomic_store_explicit(&cell->sequence, pos + 1, memory_order_release);
    return true;
}

/* Extrae un elemento (lock-free, FIFO). Devuelve NULL si la cola está vacía. */
static inline void* mpmc_pop(mpmc_queue_t* queue) {
    if (!queue) {
        return NULL;
    }
    mpmc_cell_t* cell;
    uint64_t pos = atomic_load_explicit(&queue->dequeue_pos, memory_order_relaxed);

    for (;;) {
        cell = &queue->cells[pos & MPMC_MASK];
        uint64_t seq = atomic_load_explicit(&cell->sequence, memory_order_acquire);
        int64_t dif = (int64_t)seq - (int64_t)(pos + 1);
        if (dif == 0) {
            if (atomic_compare_exchange_weak_explicit(&queue->dequeue_pos, &pos, pos + 1,
                                                      memory_order_relaxed,
                                                      memory_order_relaxed)) {
                break;
            }
        } else if (dif < 0) {
            return NULL; /* vacía */
        } else {
            pos = atomic_load_explicit(&queue->dequeue_pos, memory_order_relaxed);
        }
    }

    void* data = cell->data;
    cell->data = NULL;
    atomic_store_explicit(&cell->sequence, pos + (uint64_t)MPMC_CAPACITY,
                          memory_order_release);
    return data;
}

/* Nº de elementos en vuelo (aproximado; no atómico entre ambas posiciones). */
static inline uint64_t mpmc_count(mpmc_queue_t* queue) {
    if (!queue) {
        return 0;
    }
    uint64_t e = atomic_load_explicit(&queue->enqueue_pos, memory_order_relaxed);
    uint64_t d = atomic_load_explicit(&queue->dequeue_pos, memory_order_relaxed);
    return e - d;
}

/* Capacidad total de la cola (constante de compilación). */
static inline uint64_t mpmc_capacity(void) {
    return (uint64_t)MPMC_CAPACITY;
}

#endif /* MPMC_H */
