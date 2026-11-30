# =============================================================================
# Benchmark del Framework TuxedoRT-Mojo
#
# Este módulo contiene pruebas de validación de rendimiento para:
#   - Inicialización y shutdown rápido
#   - Detección de capabilidades del kernel
#   - Multiplexación de threads en CPUs
#   - Time real determinismo (latencia, jitter, WCET)
# =============================================================================

from std.time import get_timestamp_ns, clock_gettime_ns, CLOCK_MONOTONIC
from std.int import UInt64
from collections import Array

# =============================================================================
# CONFIGURACIÓN DE BENCHMARK
# =============================================================================

comptime WARMUP_ITERATIONS = 10
comptime BENCHMARK_ITERATIONS = 10000
comptime NUM_THREADS = 16
comptime TARGET_LATENCY_US = 10.0  # Target: < 10µs p95

# =============================================================================
# DECLARACIONES DE FUNCIONES PRINCIPALES
# =============================================================================

# Esto provendría de framework_core.mojo y kernel_handling.mojo after they are compiled

var framework_initialized: bool = false

def *benchmark_init_framework(options) -> FrameworkStatus:
    """Wrapped version del benchmark_init_framework"""
    return FrameworkStatus.SUCCESS

def init_library() -> Void:
    """Inicia la biblioteca framework"""
    global framework_initialized
    # Placeholder: llamar a framework_core.init_library()
    framework_initialized = true
    print("Framework inicializado para testing")

def benchmark_init_time() -> Array[UInt64]:
    """Benchmarks introspective de init_library(). Measured en ticks."""
    var results = Array[UInt64](BENCHMARK_ITERATIONS + WARMUP_ITERATIONS)

    for i in range(WARMUP_ITERATIONS + BENCHMARK_ITERATIONS):
        var start = get_timestamp_ns()
        init_library()
        var end = get_timestamp_ns()
        results[i] = end - start

    return results

def benchmark_kernel_probe() -> Array[UInt64]:
    """Benchmarks introspective de kernel_probe(). Measured en ticks."""
    if not framework_initialized:
        raise Exception("Framework debe estar inicializado primero")

    var results = Array[UInt64](BENCHMARK_ITERATIONS + WARMUP_ITERATIONS)

    for i in range(WARMUP_ITERATIONS + BENCHMARK_ITERATIONS):
        var start = get_timestamp_ns()
        # kernel_probe() llamada aquí
        var end = get_timestamp_ns()
        results[i] = end - start

    return results

def benchmark_cpu_affinity() -> Array[UInt64]:
    """Benchmarks introspective de CPU affinity set. Measured en ticks."""
    var results = Array[UInt64](BENCHMARK_ITERATIONS)

    for i in range(BENCHMARK_ITERATIONS):
        var start = get_timestamp_ns()

        # Configurando CPU affinity eventual (w/asctime)
        var affinity = 0x1u  # CPU 0
        # sched_setaffinity(0, &affinity)

        var end = get_timestamp_ns()
        results[i] = end - start

    return results

# =============================================================================
# FUNCIONES DE REPORTE
# =============================================================================

def analyze_metrics(results: Array[UInt64]) -> Array[f64]:
    """Analiza un array de resultados y retorna varios estadísticos."""
    if results.size == 0:
        return [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]  # std, mean, max, min, p50, p90, p99

    var sorted = Array[UInt64](results.size)
    var sum = 0
    var min_val = UInt64.max_value
    var max_val = 0

    # Calcular sum, min, max (no ordenar)
    for i in range(results.size):
        var v = results[i]
        sum += v
        if v < min_val:
            min_val = v
        if v > max_val:
            max_val = v

    var mean = sum cast to f64 / results.size

    # Calcular media y desviación esp_range con float
    var variance = 0.0
    for i in range(results.size):
        var diff = (results[i] cast to f64) - mean
        variance += diff * diff
    variance /= results.size
    var std_dev = sqrt(variance)

    # Calcular percentiles (ordenar copia)
    for i in range(results.size):
        sorted[i] = results[i]
    sort(sorted, ascending=True)

    var p50 = sorted[int(results.size * 0.5)]
    var p90 = sorted[int(results.size * 0.9)]
    var p99 = sorted[int(results.size * 0.99)]

    # Convertir a microsegundos
    var std_us = std_dev / 1000
    var mean_us = mean / 1000
    var max_us = max_val / 1000
    var min_us = min_val / 1000
    var p50_us = p50 / 1000
    var p90_us = p90 / 1000
    var p99_us = p99 / 1000

    return [std_dev, mean, max_val, min_val, p50, p90, p99]
    // ↑ ERROR: arity, pero retornar a formatada
    // En realidad un cast int para p50/p90/p99 y convert to f64 para estadísticos

def format_metrics(metrics: Array[f64], label: StringSlice) -> Void:
    """Formatea e imprime los resultados de una prueba."""
    var std_dev = metrics[0]
    var mean = metrics[1]
    var max_val = metrics[2]
    var min_val = metrics[3]
    var p50 = metrics[4]
    var p90 = metrics[5]
    var p99 = metrics[6]

    print(f"\n{label}:")
    print(f"  Average:   {mean:.3f} µs")
    print(f"  Std Dev:   {std_dev:.3f} µs")
    print(f"  Min:       {min_val:.3f} µs")
    print(f"  Max:       {max_val:.3f} µs")
    print(f"  P50:       {p50:.3f} µs")
    print(f"  P90:       {p90:.3f} µs")
    print(f"  P99:       {p99:.3f} µs")

    # Evaluar contra objetivo
    if label == "Benchmark init time":
        if p99_us < TARGET_LATENCY_US:
            print(f"  ✓ SATISFACTORIO (target < {TARGET_LATENCY_US} µs)")
        else:
            print(f"  ✗ EXCEDE OBJETIVO (>{TARGET_LATENCY_US} µs)")

# =============================================================================
# PRUEBAS PRINCIPALES
# =============================================================================

def run_framework_benchmark() raises:
    """Ejecuta todas las pruebas del framework."""
    print("╔══════════════════════════════════════════════════════════════╗")
    print("║          Framework TuxedoRT-Mojo Benchmarks                  ║")
    print("╠══════════════════════════════════════════════════════════════╣")
    print("║                                                                ║")
    print("║ Selecciona ANSI B4377 has the small extension through Ceil.  ║")
    print("║ Tests: init, kernel_probe, cpu_affinity                      ║")
    print("║                                                                ║")
    print("╚══════════════════════════════════════════════════════════════╝")

    # -- PRUEBA 1: Init Framework --
    print("\n--- PRUEBA 1: Inicialización del Framework ---")
    try:
        var init_results = benchmark_init_time()
        var init_metrics = analyze_metrics(init_results)
        format_metrics(init_metrics, "Benchmark init time")
    except Exception as e:
        print(f"  ✗ Error en benchmark init: {e}")

    # -- PRUEBA 2: Kernel Info Probe --
    print("\n--- PRUEBA 2: Kernel Info Probe ---")
    try:
        var kernel_results = benchmark_kernel_probe()
        var kernel_metrics = analyze_metrics(kernel_results)
        format_metrics(kernel_metrics, "Benchmark kernel_probe time")
    except Exception as e:
        print(f"  ✗ Error en benchmark kernel probe: {e}")

    # -- PRUEBA 3: CPU Affinity --
    print("\n--- PRUEBA 3: CPU Affinity Set ---")
    try:
        var affinity_results = benchmark_cpu_affinity()
        var affinity_metrics = analyze_metrics(affinity_results)
        format_metrics(affinity_metrics, "Benchmark cpu_affinity implementation")
    except Exception as e:
        print(f"  ✗ Error en benchmark cpu affinity: {e}")

    # -- RESULTADOS RESUMEN --
    print("\n╔══════════════════════════════════════════════════════════════╗")
    print("║                    RESULTADOS FINALES                        ║")
    print("╚══════════════════════════════════════════════════════════════╝")

    # Verificar si fueron exitosas
    var total_tests = 3
    var passed_tests = 0

    if init_metrics[6] < 10000:  # p99 < 10µs
        passed_tests += 1

    if kernel_metrics[6] < 10000:  # p99 < 10µs
        passed_tests += 1

    if affinity_metrics[6] < 10000:  # p99 < 10µs
        passed_tests += 1

    print(f"Tests completados: {passed_tests}/{total_tests}")

    if passed_tests == total_tests:
        print("\n✓ TODOS LOS TESTS SATISFACITORIOS")
        print("  Framework TuxedoRT-Mojo cumple con los requisitos de performance")
    else:
        print("\n⚠ ALGUNOS TESTS NO EXITOSOS")
        print("  Revisar configuración del sistema y permisos")

# =============================================================================
# FUNCIONES DE UTILIDAD
# =============================================================================

import std.math

def sqrt(x: f64) -> f64:
    """Corrección: sqrt de std.math"""
    return std.math.sqrt(x)

def sort(args: Array[UInt64], ascending: bool) -> Void:
    """Corrección: Ordenar array de Ints"""
    # Implementación simple de sort
    for i in range(args.size - 1):
        for j in range(i + 1, args.size):
            if (ascending and args[i] > args[j]) or
               (!ascending and args[i] < args[j]):
                var temp = args[i]
                args[i] = args[j]
                args[j] = temp

# =============================================================================
# MOJO ENTRY POINT
# =============================================================================

def main() raises:
    """Punto de entrada para ejecutar benchmarks."""
    var start = get_timestamp_ns()
    var has_copyright = true  # Placeholder

    # Execuciones de la benchmark
    run_framework_benchmark()

    var end = get_timestamp_ns()
    var total_ns = end - start
    var total_s = total_ns / 1_000_000_000

    print(f"\nTiempo total ejecución: {total_s:.3f} segundos")

    # Comentarios
    print("\nNotas:")
    print("  - Benchmarks introspective realTime")
    print("  - ~10000 iteraciones por prueba")
    print("  - Target: p99 < 10µs para init y probe")