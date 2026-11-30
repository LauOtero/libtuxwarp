# =============================================================================
# Ejemplo Completo del Framework TuxedoRT-Mojo
#
# Demuestra el uso end-to-end de la capa de mojo del framework contra la ABI C
# real de `libtuxwarp.so.0.1.0`:
#   1. Identidad y versión del ABI (`abi_version`, `abi_version_string`).
#   2. Detección de plataforma (`detect_platform`) y sondeo de capacidades del
#      kernel F5 (`probe_kernel_info5`).
#   3. Construcción de la configuración con `TuxRTConfigBuilder` y su traducción
#      al espejo ABI `config_t` (`framework_config_from_options`).
#   4. Arranque del kernel, publicación/consumo de eventos y benchmark RT.
#   5. Observabilidad: contadores atómicos y autotest de colas lock-free.
#   6. Transporte unificado multi-NIC (SIRC): creación, registro y failover.
#
# El ejemplo degrada con elegancia: si el kernel requiere módulo/root y no está
# disponible, `tuxwarp_init` lanza y se continúa con el resto de subsistemas.
#
# Requisitos:
#   - `libtuxwarp.so` accesible (ruta de enlace en la SDK).
#   - Permisos root para CPU affinity, mlockall y AF_PACKET (opcional).
#
# Uso:
#   mojo build examples/mojo/framework/framework_example.mojo -o /tmp/fw \
#     -Xlinker -L$SDK -Xlinker -ltuxwarp -Xlinker -rpath -Xlinker $SDK
#   LD_LIBRARY_PATH=$SDK /tmp/fw
#
# Sintaxis verificada contra Mojo 1.2.0: `def`/`var`/`comptime`, `EnumLike`,
# `external_call`, `Tuple`, `try/except`, sin f-strings ni `enum` nativo.
# =============================================================================

from std.memory import stack_allocation

import framework_core
import framework_types
import kernel_handling
import observability_wrapper
import sirc_wrapper

# =============================================================================
# Configuración del ejemplo
# =============================================================================

# Duración del benchmark RT (segundos).
comptime BENCHMARK_DURATION_SEC = 1

# =============================================================================
# Secuencia principal
# =============================================================================

def main() raises:
    print("=== TuxedoRT-Mojo Framework - Ejemplo Completo ===\n")

    # --- 1) Identidad ABI -----------------------------------------------------
    print("[1/6] Identidad ABI de libtuxwarp...")
    print("  abi_version:        ", framework_core.abi_version())
    print("  abi_version_string: ", framework_core.abi_version_string())
    print("  platform:           ", framework_core.detect_platform().name())

    # --- 2) Capacidades del kernel (F5) ---------------------------------------
    print("\n[2/6] Sondeo de capacidades del kernel (F5)...")
    var kprobe = kernel_handling.probe_kernel_info5()
    print("  status: ", kprobe[0].name())
    print(kernel_handling.kernel_info5_summary(kprobe[1]))
    print(
        "  cpu0_isolated:",
        kernel_handling.kernel_cpu_isolated(kprobe[1], UInt32(0)),
    )

    # --- 3) Configuración (builder) -------------------------------------------
    print("\n[3/6] Configuración del framework (TuxRTConfigBuilder)...")
    var options = (
        framework_types.TuxRTConfigBuilder()
        .cpu_isolation(framework_types.preset_cpu_latency_critical())
        .scheduler_strategy(framework_types.SchedulerStrategy.FIFO_PRIORITIZED)
        .memory_lock_all(True)
        .mode_latency(True)
        .build()
    )
    print("  mode_latency:      ", options.mode_latency)
    print("  scheduler.value:   ", options.scheduler_strategy.value)
    var fw_cfg = framework_core.framework_config_from_options(options)
    print("  config num_cpus:   ", fw_cfg.num_cpus)
    print("  config lock_memory:", fw_cfg.lock_memory)

    # --- 4) Kernel + eventos + benchmark --------------------------------------
    print("\n[4/6] Arranque del kernel y benchmark RT...")
    var handle = framework_core.TuxWarpHandle()
    var kernel_up = False
    try:
        handle = framework_core.tuxwarp_init(fw_cfg)
        kernel_up = handle.is_valid()
    except e:
        print("  init no disponible (requiere módulo/root):", e)

    if kernel_up:
        print("  handle válido: True")
        var payload = stack_allocation[8, UInt8]()
        for i in range(8):
            payload[unsafe_offset=i] = UInt8(i)
        print(
            "  event_publish:",
            framework_core.event_publish(handle, payload, UInt32(8)).name(),
        )
        var ev = framework_core.event_subscribe(handle, UInt32(1000))
        print("  event_subscribe:", ev[0].name(), "seq:", ev[1].sequence)
        try:
            var m = framework_core.benchmark_run(
                handle,
                framework_core.BenchmarkMode.MODE_LATENCY,
                UInt32(BENCHMARK_DURATION_SEC),
            )
            print("  benchmark avg_ns:", m.avg_latency_ns, "wcet_ns:", m.wcet_ns)
            print("  metrics_report:", framework_core.metrics_report(m).name())
        except e2:
            print("  benchmark no disponible:", e2)
        print("  shutdown:", framework_core.tuxwarp_shutdown(handle).name())
    else:
        print("  (kernel no arrancado; se omiten eventos y benchmark)")

    # --- 5) Observabilidad ----------------------------------------------------
    print("\n[5/6] Observabilidad (contadores + autotest lock-free)...")
    var counters = stack_allocation[1, observability_wrapper.Counters]()
    observability_wrapper.counters_init(counters)
    observability_wrapper.counters_add(
        counters, observability_wrapper.COUNTER_FIELD_PUBLISHED, UInt64(10)
    )
    observability_wrapper.counters_add(
        counters, observability_wrapper.COUNTER_FIELD_CONSUMED, UInt64(8)
    )
    observability_wrapper.counters_print(counters, "ejemplo")
    var lf = stack_allocation[1, observability_wrapper.LockfreeStats]()
    print(
        "  selftest_ring:",
        observability_wrapper.selftest_ring(UInt64(65536), lf).name(),
    )
    print("  ring limpio (sin pérdidas ni duplicados):", lf[unsafe_offset=0].is_clean())

    # --- 6) SIRC (transporte multi-NIC) --------------------------------------
    print("\n[6/6] Transporte unificado multi-NIC (SIRC)...")
    var sirc_cfg = sirc_wrapper.SircMultiNicConfig()
    var pair = sirc_wrapper.sirc_create_multi(
        sirc_cfg, UInt64(sirc_wrapper.TUXWARP_MAX_ADAPTERS)
    )
    print("  create_multi:", pair[0].name())
    if pair[1].is_valid():
        # Registro EtherTux sobre `eth0` (degrada a error si la interfaz no
        # existe o faltan permisos). Para EtherCAT se usaría
        # `sirc_wrapper.sirc_register_ethercat(pair[1], "eth0")`.
        print(
            "  register_ethertux(eth0):",
            sirc_wrapper.sirc_register_ethertux(pair[1], "eth0").name(),
        )
        var agg = stack_allocation[1, sirc_wrapper.AggregateStats]()
        print(
            "  get_aggregate_stats:",
            sirc_wrapper.sirc_get_aggregate_stats(pair[1], agg).name(),
        )
        sirc_wrapper.sirc_destroy_multi(pair[1])
        print("  destroy_multi: ok")

    print("\n=== Ejemplo completado ===")
