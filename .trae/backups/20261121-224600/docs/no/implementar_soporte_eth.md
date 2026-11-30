**Informe de Arquitectura de Software Embebido**
**Proyecto:** ChronosRT Master — Capa de Tiempo Real Determinista
**Para:** Arquitecto de Software Embebido
**Asunto:** Análisis estructural, universalización de la HAL de red y alineación con EtherCAT/EtherTux

---

### 📑 Índice Detallado

1.  **Resumen Ejecutivo**
2.  **Análisis del Estado Actual del Repositorio ChronosRT_MASTER**
    2.1. Posicionamiento y Alcance
    2.2. Pilas de Protocolos: EtherCAT y EtherTux
    2.3. HAL de Aceleración y Plataformas Soportadas
3.  **Fundamento Técnico de la Purga: El Determinismo como Requisito No Negociable**
    3.1. La Naturaleza No Determinista del Bus USB
    3.2. El Caso de las SBC sin Ethernet Nativo
    3.3. Contraste con los Protocolos Industriales (EtherCAT y EtherTux)
4.  **Arquitectura Propuesta para la Universalización de la HAL de Red**
    4.1. Contrato HAL Expandido (`chronosrt_hwaccel.h`)
    4.2. Sonda Adaptativa Universal y Multi-Capa (`chronosrt_net_probe.c`)
    4.3. Motores de Emulación por Software como Mecanismo de Fallback
5.  **Plan de Implementación por Fases**
    - Fase 0: Auditoría y Refactorización de la Sonda
    - Fase 1: Purga Definitiva de Perfiles No Aptos y Bloqueo en Runtime
    - Fase 2: Desarrollo de los Motores de Emulación y Autocalibración
    - Fase 3: Integración con EtherTux y Validación de Determinismo
6.  **Conclusión y Recomendaciones Estratégicas**

---

### 1. Resumen Ejecutivo

El repositorio **ChronosRT_MASTER** se consolida como una **capa de tiempo real determinista en espacio de usuario** para Linux, diseñada para convertir SBCs (ARM64/ARMv7) y sistemas x86-64 en nodos de comunicación industrial. Su valor diferencial reside en la implementación autónoma de dos pilas de protocolos sobre `AF_PACKET`: **EtherCAT** (EtherType `0x88A4`) y **EtherTux** (EtherType `0x88B5`), una alternativa determinista sobre Ethernet comercial.

La documentación actual del repositorio reconoce implícitamente la existencia de interfaces USB (prefijo `enx`), pero **no establece una política de rechazo explícita** para las mismas. Dado que el objetivo del proyecto es la ultra alta precisión cinemática (CNC, impresión 3D industrial, corte láser), cualquier variación temporal superior a unos pocos microsegundos es destructiva. Por tanto, **es mandatorio purgar de raíz cualquier ruta de comunicación que transite por el bus USB**, ya sea una SBC que dependa exclusivamente de un dongle USB-Ethernet o una interfaz USB integrada.

Este informe propone una evolución de la arquitectura que **universaliza la detección de capacidades** para cualquier driver Ethernet en kernels 6.x/7.x (y 5.x-RT), **elimina el soporte para hardware no determinista** y **alinea el comportamiento del sistema con las garantías de EtherCAT y EtherTux**: ciclos acotados, jitter controlado y degradación predecible.

---

### 2. Análisis del Estado Actual del Repositorio ChronosRT_MASTER

#### 2.1. Posicionamiento y Alcance

ChronosRT Master no es un kernel ni un reemplazo de PREEMPT_RT; es una biblioteca C11 (`libchronosrt.so`) que explota un kernel RT ya ajustado y **degrada de forma controlada** cuando falta aceleración por hardware. Esta filosofía de "degradación controlada" es la clave para abordar la universalidad: el sistema debe ser capaz de operar sobre una amplia gama de hardware, pero **sabiendo exactamente cuándo el hardware no es apto y actuando en consecuencia**.

#### 2.2. Pilas de Protocolos: EtherCAT y EtherTux

El repositorio implementa dos pilas con filosofías complementarias:

- **EtherCAT (Maestro Autónomo)**: Conforme a IEC 61158 / ETG.1000, sobre `AF_PACKET`, sin SOEM ni IgH. Incluye enumeración de interfaces, construcción/parseo de datagramas, escaneo de bus, configuración FMMU/SM, máquina de estados `INIT → PREOP → SAFEOP → OP`, Distributed Clocks (`sync0`/`sync01`) y CoE/SDO. EtherCAT es un estándar industrial consolidado para comunicación determinista con ciclos inferiores a 100 µs.
- **EtherTux v0.1.0**: Ethernet comercial determinista. Superframe de 1 ms con ventanas dedicadas por clase de tráfico (QoS P0–P5), FEC Reed-Solomon RS(10,8)/RS(16,8) para recuperación de pérdidas sin retransmisión, LAPM, ET-Sync, ET-WKC, Hot Connect y Flow Aggregator.

Ambos protocolos comparten la misma HAL de aceleración (CRC-32C por instrucción, GF(2^8), Reed-Solomon SIMD, sondeo PHC/Launch Time) y dependen críticamente de la **predictibilidad del bus subyacente**.

#### 2.3. HAL de Aceleración y Plataformas Soportadas

La HAL actual realiza un **sondeo en tiempo de ejecución** mediante `/proc/self/auxv`, CPUID y `ETHTOOL_GET_TS_INFO`, emitiendo código SIMD solo tras verificar la capacidad del host. Las plataformas objetivo son SBCs ARM64/ARMv7 y sistemas x86-64. Sin embargo, la documentación **no distingue entre interfaces Ethernet nativas (PCIe, device-tree) y adaptadores USB**, lo que constituye una **laguna de seguridad determinista** que debe cerrarse.

---

### 3. Fundamento Técnico de la Purga: El Determinismo como Requisito No Negociable

#### 3.1. La Naturaleza No Determinista del Bus USB

El bus USB opera mediante un **árbitro central (host controller)** que gestiona las transacciones en tramas de 1 ms. Aunque el protocolo USB puede ser determinista en teoría, en la práctica los adaptadores Ethernet-USB introducen **latencias multitrama y picos de jitter no acotados** debido a la gestión de interrupciones del controlador XHCI y a la compartición del bus con otros dispositivos. En aplicaciones de control numérico, se ha documentado que los adaptadores USB-C a Ethernet son una causa frecuente de errores de comunicación y latencias impredecibles.

> **Advertencia formal para el arquitecto:** Un adaptador Ethernet-USB **no está diseñado para tiempo real determinista**. Su uso en ChronosRT Master invalida las garantías de WCET (Worst-Case Execution Time) y puede provocar desde un acabado superficial deficiente en mecanizado de 5 ejes hasta colisiones de ejes en impresión 3D industrial. **Debe ser bloqueado en runtime, sin excepciones.**

#### 3.2. El Caso de las SBC sin Ethernet Nativo

SBCs como la **Raspberry Pi Zero 2 W** carecen de controladora Ethernet cableada integrada en los buses nativos (PCIe/AXI). Dependen exclusivamente de Wi-Fi (no determinista por naturaleza) o de un dongle USB-Ethernet externo. **Ninguna de estas rutas cumple los requisitos de ChronosRT**. La documentación del repositorio ya menciona estas plataformas en el contexto de compilación (`--sbc bpi-m2-zero`), pero no las excluye explícitamente del modo de producción determinista. Esta exclusión debe hacerse **explícita y verificable en tiempo de compilación y de ejecución**.

#### 3.3. Contraste con los Protocolos Industriales (EtherCAT y EtherTux)

EtherCAT fue diseñado específicamente para superar la naturaleza no determinista del Ethernet estándar, procesando tramas en hardware a su paso por cada nodo y evitando la pila TCP/IP en el nivel de fieldbus. EtherTux, por su parte, logra determinismo sobre Ethernet comercial mediante un superframe de 1 ms con ventanas TDMA y QoS estricta. **Ambos protocolos presuponen un medio físico predecible**. Introducir un bus USB en la cadena rompe esta presuposición y hace que las garantías de ambos protocolos sean inválidas.

---

### 4. Arquitectura Propuesta para la Universalización de la HAL de Red

#### 4.1. Contrato HAL Expandido (`chronosrt_hwaccel.h`)

La estructura `ChronosRT_net_caps_t` debe ampliarse para capturar la idoneidad del bus y las capacidades reales del driver, no solo del hardware:

```c
typedef struct {
    ChronosRT_net_driver_t driver_type;
    bool has_hw_timestamp;    /* TX/RX IEEE 1588v2 en PHY */
    bool has_launch_time;     /* SO_TXTIME/ETF real */
    bool has_hw_taprio;       /* IEEE 802.1Qbv (Shaper TDMA) */
    uint32_t hardware_queues; /* Colas físicas del chip */
    
    // --- CAMPOS PARA UNIVERSALIDAD Y SEGURIDAD DETERMINISTA ---
    bool is_usb_bus;          /* TRUE si la interfaz está en bus USB */
    bool is_native_pcie;      /* TRUE si está en PCIe/AXI nativo */
    uint64_t phc_clock_id;    /* ID del reloj PTP asociado (si existe) */
    bool has_ptp_multicast;   /* Soporte para filtrado PTP en HW */
    uint32_t max_mtu;         /* Tamaño máximo de trama (zero-copy) */
} ChronosRT_net_caps_t;
```

#### 4.2. Sonda Adaptativa Universal y Multi-Capa (`chronosrt_net_probe.c`)

La sonda actual basada en `ioctl(SIOCETHTOOL)` es correcta para consultar capacidades, pero **insuficiente para detectar el bus**. Se propone una detección en tres capas:

1.  **Detección de Bus por `sysfs` (Capa 1 — Innegociable):**
    ```c
    char path[256];
    snprintf(path, sizeof(path), "/sys/class/net/%s/device", ifname);
    char resolved_path[PATH_MAX];
    if (realpath(path, resolved_path) != NULL) {
        if (strstr(resolved_path, "/usb") != NULL) {
            caps->is_usb_bus = true;
            return -2; /* Rechazo inmediato: bus no determinista */
        }
        caps->is_native_pcie = (strstr(resolved_path, "/pci") != NULL);
    }
    ```
    Esta verificación invalida **cualquier** adaptador USB (RTL8152, AX88179, etc.) sin depender de una lista estática de drivers.

2.  **Detección de Driver y Capacidades (Capa 2):** Consulta a `ETHTOOL_GDRVINFO` y `ETHTOOL_GET_TS_INFO`, con una tabla de drivers extensible (`igb`, `igc`, `ixgbe`, `e1000e`, `r8169`, `r8125`, `stmmac`, `enetc`, `lan966x`, `macb`, `tsnep`) y **fallback a `CHRONOSRT_DRIVER_UNKNOWN`** con todas las capacidades en `false`.

3.  **Prueba Empírica de `SO_TXTIME` y `TAPRIO` (Capa 3):** Verificación en runtime de que el driver y el hardware soportan realmente las APIs de pacing y shaper, no solo que las anuncian.

#### 4.3. Motores de Emulación por Software como Mecanismo de Fallback

Cuando la sonda detecta carencias (p. ej., `r8169` sin PHC, o `stmmac` sin TAPRIO), ChronosRT debe activar los motores de emulación:

- **Pacing Híbrido (sleep-then-spin)**: `clock_nanosleep` para plazos lejanos y spinning sobre CPU aislada con `__builtin_ia32_pause()` (x86) o `yield` (ARM) para los últimos ~55 µs.
- **Shaper TDMA Atómico**: `timerfd` absoluto con prioridades `SCHED_FIFO 99` y barrera atómica (`stdatomic.h`) que inhibe las colas de baja prioridad (P3–P5) durante la ventana crítica del superframe de 1 ms.
- **Timestamping RX por Software**: Lectura de `rdtsc`/`cntvct_el0` inmediatamente después de `recv(..., MSG_DONTWAIT)`, calibrada contra `CLOCK_MONOTONIC_RAW`.

Estos motores **garantizan que EtherTux mantenga su determinismo incluso sobre hardware sin aceleración nativa**, cumpliendo con la filosofía de degradación controlada del repositorio.

---

### 5. Plan de Implementación por Fases

| Fase | Objetivo | Entregables | Criterio de Aceptación |
| :--- | :--- | :--- | :--- |
| **Fase 0** | Auditoría y refactorización de la sonda | `chronosrt_net_probe.c` con detección `sysfs` + tabla de drivers extensible | La sonda rechaza cualquier interfaz en `/usb` con código `-2` |
| **Fase 1** | Purga definitiva de perfiles no aptos | `scripts/lib/sbc.sh` sin soporte para RPi Zero 2 W; aserción de aborto si se detecta bus USB en build | `./scripts/build.sh --sbc bpi-m2-zero` falla con mensaje explícito |
| **Fase 2** | Motores de emulación y autocalibración | `ChronosRT_et_software_pacing` con `spin_threshold` autocalibrado; barrera atómica TDMA; timestamping RX calibrado | Latencia P99 < 50 µs sobre `r8169` en superframe de 1 ms |
| **Fase 3** | Integración con EtherTux y validación | Pruebas de determinismo con `cyclictest`/`oslat` integradas en `chronosrt-verify`; documentación de kernels 5.x-RT, 6.x y 7.x | 10 suites / 547 aserciones pasan en x86-64 (igc) y SBC (enetc/stmmac) |

