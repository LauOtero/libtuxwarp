/*
 * fastclock.h — Reloj monotónico de alta resolución (pilar hot-path, I+D+i).
 *
 * MOTIVACIÓN
 * ----------
 * get_timestamp_ns() se invoca varias veces por iteración en los caminos
 * calientes (event_wait, hilos de benchmark, watchdog). `clock_gettime` es un
 * vDSO que, aun sin syscall, cuesta ~20-30 ns y contiene ramificaciones. Esta
 * capa ofrece una lectura de ~10-15 ns usando el CONTADOR DE CICLOS del propio
 * CPU, calibrado una sola vez contra CLOCK_MONOTONIC:
 *
 *   · x86-64  : TSC (Time-Stamp Counter) si es INVARIANTE (CPUID.80000007h:EDX[8]).
 *                Frecuencia vía CPUID.15h (cristal × ratio) o calibración.
 *   · AArch64 : CNTVCT_EL0 a CNTFRQ_EL0 (contador virtual del sistema).
 *   · Otros   : se degrada a CLOCK_MONOTONIC puro.
 *
 * GARANTÍAS
 * ---------
 *   · Monotónico: el conteo de ciclos de una fuente invariante nunca retrocede.
 *   · Época compatible: el instante base se ancla a CLOCK_MONOTONIC, de modo que
 *     fastclock_now_ns() ≈ CLOCK_MONOTONIC en ns (los demás relojes del sistema
 *     siguen siendo comparables).
 *   · Sin asignación dinámica, sin syscalls en el camino caliente y sin bloqueo.
 *   · Conversión ciclos→ns por multiplicación en punto fijo 32.32 (SIN `idiv`).
 *
 * WCET: fastclock_now_ns() es una carga alineada (bandera de estado) + `rdtscp`
 * (o `mrs`) + una multiplicación-128. El bucle de calibración (solo en la
 * primera llamada) está acotado a 4 ventanas de 100 ms y debe ejecutarse en
 * arranque, nunca en el camino de tiempo real.
 */
#ifndef FASTCLOCK_H
#define FASTCLOCK_H

#include "api/abi.h"
#include "libtuxwarp/libtuxwarp.h"

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Inicializa el reloj rápido. Idempotente y thread-safe. Devuelve SUCCESS
 * siempre (la ausencia de fuente rápida se resuelve con el fallback). */
API status_t fastclock_init(void);

/* true si la fuente de alta resolución (TSC/CNTVCT) está activa. */
API bool fastclock_available(void);

/* Reloj monotónico en ns. Nunca bloquea. Si no hay fuente rápida, usa
 * CLOCK_MONOTONIC. Aproximadamente 10-15 ns por lectura en x86-64. */
API uint64_t fastclock_now_ns(void);

/* Frecuencia de la fuente rápida en Hz (0 si se está usando el fallback). */
API uint64_t fastclock_hz(void);

#ifdef __cplusplus
}
#endif

#endif /* FASTCLOCK_H */
