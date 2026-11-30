/*
 * simd.h — Capa SIMD portable con dispatch EN TIEMPO DE EJECUCIÓN.
 *
 * PROBLEMA QUE RESUELVE
 * ---------------------
 * La versión anterior elegía el kernel SIMD con macros de COMPILACIÓN
 * (`#if defined(__AVX512F__)` / `__AVX2__` / `ARCH_ARM64`). Eso ataba el
 * binario a la CPU del host de build: si el host tenía AVX-512 y el destino no,
 * la .so moría con SIGILL; y si el host era débil, el binario no tenía
 * aceleración aunque el destino sí la soportara.
 *
 * MODELO ACTUAL (idéntico al de hwaccel.c)
 * ----------------------------------------
 *   1. El binario base se compila con la ISA BASE de la arquitectura
 *      (x86-64: SSE2; AArch64: NEON; RV64: GC). Es PORTABLE entre todas las
 *      CPUs de esa arquitectura.
 *   2. Cada kernel acelerado se aísla en una función independiente con
 *      `__attribute__((target(...)))`, de modo que el compilador NO emite esas
 *      instrucciones fuera de ellas.
 *   3. La CPU se sondea EN TIEMPO DE EJECUCIÓN (CPUID+XGETBV en x86-64,
 *      baseline NEON en AArch64, escalar en RV64) y la mejor ruta VERIFICADA
 *      se publica UNA sola vez (tabla de punteros congelada en simd_init()),
 *      tras lo cual el camino caliente sólo hace una carga atómica + salto.
 *
 * GARANTÍAS
 * ---------
 *   · `simd_batch_zero` / `simd_batch_copy` / `simd_memcpy` son BIT-EXACTOS
 *     respecto de la referencia portable (ceros y copia), sean cuales sean las
 *     instrucciones usadas ⇒ cualquier backend es intercambiable.
 *   · `simd_hash` es un hash NO criptográfico de valor DEFINIDO POR EL BACKEND
 *     activo. El backend queda CONGELADO en simd_init(), por lo que una misma
 *     ejecución siempre produce el mismo valor; el valor no se compara entre
 *     máquinas (no es un CRC ni una firma).
 *   · Tras simd_init(), todas las funciones son reentrantes y async-signal-safe
 *     (sin bloqueos, sin asignación dinámica, sin I/O).
 */
#ifndef SIMD_H
#define SIMD_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "libtuxwarp/libtuxwarp.h"

/*
 * Referencia portable del hash (siempre compilable, sin intrínsecos).
 * Es la implementación escalar de `simd_hash`; sirve de respaldo universal y
 * de elemento de comparación en los tests.
 */
static inline uint32_t simd_hash_fallback(const void* data, size_t size) {
    const uint32_t* ptr = (const uint32_t*)data;
    uint32_t hash = 0x45d9f3b;

    while (size >= 4) {
        hash ^= ptr[0];
        hash = (hash << 5) | (hash >> 27);
        hash = hash * 0x45d9f3b;
        ptr++;
        size -= 4;
    }

    return hash;
}

/* ------------------------------------------------------------------ */
/* Arranque y diagnóstico                                             */
/* ------------------------------------------------------------------ */

/* Construye el estado de dispatch (sondeo de CPU + verificación + publicación).
 * Debe invocarse en arranque. Idempotente y thread-safe (pthread_once). */
API void        simd_init(void);

/* Nombre del backend activo: "avx512" | "avx2" | "sse2" | "neon" | "portable". */
API const char* simd_backend_name(void);

/* Re-verifica el backend activo contra la referencia portable. Devuelve 0 si
 * todo es correcto; si falla, degrada a "portable" y devuelve el nº de fallos. */
API uint32_t    simd_selftest(void);

/* ------------------------------------------------------------------ */
/* Operaciones de datapath                                            */
/* ------------------------------------------------------------------ */

/* Rellena `count` bytes con cero. Bit-exacto respecto a memset(...,0,count). */
API void     simd_batch_zero(void* ptr, size_t count);

/* Copia `count` bytes de `src` a `dst`. Bit-exacto respecto a memcpy. */
API void     simd_batch_copy(void* dst, const void* src, size_t count);

/* Copia vectorizada con dispatch runtime. Reemplaza al antiguo macro
 * `simd_memcpy` (que fijaba el kernel en compilación). */
API void     simd_memcpy(void* __restrict__ dst, const void* __restrict__ src, size_t size);

/* Hash no criptográfico del búfer. Valor definido por el backend activo. */
API uint32_t simd_hash(const void* data, size_t size);

#endif /* SIMD_H */
