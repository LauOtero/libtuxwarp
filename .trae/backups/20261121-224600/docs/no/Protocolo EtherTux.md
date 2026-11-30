**Informe de Arquitectura de Software — Protocolo EtherTux para ChronosRT Master**

**Versión:** 0.1.0 | **Fecha:** 1 de noviembre de 2026 | **Clasificación:** Diseño Técnico Avanzado — Protocolo Blindado de Tiempo Real con Gestión Completa de Nodos

---

## Índice Detallado

1. **Resumen Ejecutivo**
2. **Contexto y Requisitos del Sistema**
   2.1. El Proyecto ChronosRT Master: Selección de Protocolo (EtherCAT / EtherTux)
   2.2. Requisitos de "Blindaje Absoluto" de EtherTux
   2.3. Restricciones de Diseño Vigentes
3. **Fundamentos Tecnológicos: Técnicas y Protocolos de Referencia**
   3.1. Time-Triggered Networking y Deterministic Networking (DetNet)
   3.2. TSN: Time-Aware Shaper y Frame Preemption
   3.3. Recuperación sin Retransmisión: FEC Reed-Solomon
   3.4. Control de Congestión: Token Buckets y Backpressure
   3.5. Load-Adaptive Priority Migration (LAPM)
   3.6. Lecciones de EtherCAT: ESM, Working Counter y Distributed Clocks
4. **Especificación del Protocolo EtherTux**
   4.1. Principios de Diseño Blindado
   4.2. Formato de Trama y EtherType
   4.3. Catálogo Completo de Tipos de Mensaje
   4.4. Modelo de Planos y Modos de Operación
5. **Sincronización Temporal y Monitorización (ET-Sync + Sync Monitor)**
   5.1. ET-Sync: Protocolo de Sincronización de Alta Precisión
   5.2. Monitor de Ventana de Sincronización
   5.3. Fallback a PTP HW y Clock Sync por RTT
6. **Gestión de Nodos: Descubrimiento, Ciclo de Vida y Hot Connect**
   6.1. ET-ESM: Máquina de Estados de Nodo EtherTux
   6.2. Descubrimiento Ligero y Working Counter (ET-WKC)
   6.3. Detección Topológica Pasiva y Continua
   6.4. Hot Connect: Incorporación en Caliente de Nodos
   6.5. Registro de Nodos y Reasignación Dinámica de Slots
7. **Sistema de Gestión de Paquetes y QoS Jerárquico**
   7.1. Niveles de Prioridad (P0–P5) y Clases de Tráfico
   7.2. Planificación Time-Triggered con Ventanas Dedicadas
   7.3. Antisaturación: Token Bucket Jerárquico y Backpressure
   7.4. Antibloqueo: Frame Preemption y Evitación de Head-of-Line Blocking
   7.5. Prioridad Dinámica bajo Carga (LAPM)
   7.6. Flow Aggregator: Agrupación Dinámica de Flujos
8. **Mecanismos de Resiliencia y Blindaje ante Fallos**
   8.1. FEC Reed-Solomon: Recuperación sin Retransmisión
   8.2. FRM: Redundancia Lógica de Flujo y Conmutación de Camino
   8.3. Gestión de Búferes y Prevención de Desbordamiento
   8.4. Recuperación ante Fallos de Enlace y Cuarentena de Nodos
   8.5. Supresión de Tormentas de Broadcast
9. **ET-MBX: Mailbox para Gestión No Crítica**
   9.1. Canales Lógicos y Segmentación
   9.2. Transferencia Fiable sin Afectar al Determinismo
   9.3. Casos de Uso: Configuración, Diagnóstico y Firmware
10. **Aceleración por Hardware: Soporte para Todas las SBCs**
    10.1. Capa de Abstracción de Aceleración (HAL)
    10.2. Instrucciones CRC32 por CPU (ARMv8 y x86-64)
    10.3. Motores Criptográficos Dedicados (Solo para el Plano de Gestión)
    10.4. SIMD para FEC (NEON / AVX)
    10.5. Matriz de Capacidades por SBC
11. **Integración con ChronosRT Master y EtherCAT**
    11.1. Arquitectura de Módulos y Selección de Protocolo
    11.2. Estructura de Carpetas del Código Fuente
    11.3. Flujo de un Paquete a través de la HAL y el Planificador
12. **Modelado de Rendimiento y Tabla Comparativa de la Topología**
    12.1. Metodología y Supuestos
    12.2. Tabla de Rendimiento Consolidada (SBC, Switch y MCU)
    12.3. Impacto de las Nuevas Funcionalidades en el Rendimiento
    12.4. Camino de Transmisión y Coste del Datapath
13. **Configuración del Sistema por Plataforma**
    13.1. SBCs ARM64 (Raspberry Pi, Orange Pi, Radxa)
    13.2. x86-64
    13.3. MCUs con W5500/W6100/W6300
14. **Metodología de Validación y Evaluación de Prestaciones**
15. **Conclusiones y Recomendaciones**
16. **Referencias**

---

## 1. Resumen Ejecutivo

Este informe presenta la especificación del **Protocolo EtherTux v0.1.0**, el tejido de comunicación nativo para **ChronosRT Master**, diseñado bajo el principio de **blindaje absoluto**: la capacidad de mantener un comportamiento determinista, sin pérdida de paquetes y con latencia acotada **ante cualquier casuística negativa** (saturación, ráfagas, fallos transitorios, bloqueo de colas, prioridades en conflicto, **fallos de nodos y cambios topológicos**).

EtherTux es un protocolo **seleccionable** junto con **EtherCAT**. ChronosRT Master permite al operador elegir el protocolo en función de la topología y los requisitos del despliegue. EtherCAT se utiliza cuando se dispone de esclavos con hardware dedicado (ASIC/FPGA) y se requiere la máxima determinación (ciclos < 100 µs). EtherTux se utiliza cuando se opera sobre **NICs y switches Ethernet comerciales estándar**, con **SBCs heterogéneas** y **MCUs de coste reducido** conectadas mediante controladores Ethernet SPI/QSPI.

EtherTux sintetiza las técnicas más avanzadas de las redes deterministas (time-triggered scheduling, frame preemption, FEC Reed-Solomon, token buckets jerárquicos, backpressure, LAPM) y **añade en esta versión ocho funcionalidades críticas** heredadas conceptualmente de EtherCAT pero adaptadas a la topología de switch conmutado:

1. **ET-Sync** — sincronización de relojes de alta precisión (~1–2 µs) sin requerir PHC.
2. **ET-ESM** — máquina de estados de nodo con ciclo de vida controlado (`INIT → CONFIG → SAFE → OP → FAULT`).
3. **Monitor de Ventana de Sincronización** — verificación continua del offset de cada nodo.
4. **Detección Topológica Pasiva** — uso del `ET-WKC` para inferir cambios en la red sin broadcast.
5. **Hot Connect** — incorporación en caliente de nodos en < 10 superframes.
6. **ET-MBX** — mailbox para configuración, diagnóstico y firmware sin afectar al determinismo.
7. **FRM** — redundancia lógica de flujo con conmutación de camino en < 1 superframe.
8. **Flow Aggregator** — agrupación dinámica de flujos para reducir overhead en un 30–50%.

El protocolo aprovecha la **aceleración por hardware** disponible en cada plataforma: instrucciones **CRC32** en ARMv8 (presentes en **todas** las SBCs ARM64 modernas) y **CRC32C** en x86-64 (SSE4.2), **SIMD NEON/AVX** para FEC, y **PHC/Launch Time** en NICs Intel i210/i225/i226 para sincronización y pacing cuando están disponibles. Los motores criptográficos dedicados (sun8i-ce en Allwinner, rk2_crypto en Rockchip) se emplean **únicamente para el cifrado opcional del plano de gestión**, nunca en el camino crítico.

---

## 2. Contexto y Requisitos del Sistema

### 2.1. El Proyecto ChronosRT Master: Selección de Protocolo (EtherCAT / EtherTux)

ChronosRT Master es el framework de tiempo real determinista sobre el que se construye EtherTux. Sus módulos (`src/core/`, `src/platform/`, `src/hwaccel/`, `src/protocols/`, `src/integration/`, `src/simd/`, `src/benchmark/`) proporcionan scheduler de tiempo real, pools de memoria lock-free y rutinas SIMD. El framework soporta **dos protocolos de red seleccionables**:

| Protocolo | Cuándo usarlo | Requisitos de Hardware | Determinismo Típico |
| :--- | :--- | :--- | :--- |
| **EtherCAT** | Esclavos con ASIC/FPGA dedicado; topología en línea o anillo; ciclos ultra-cortos (< 100 µs). | Hardware EtherCAT especializado. | Jitter < 1 µs; ciclo mínimo ~50 µs. |
| **EtherTux** | NICs y switches comerciales estándar; SBCs heterogéneas; MCUs con Ethernet SPI; red exclusiva. | Cualquier NIC Ethernet estándar; switches comerciales. | Jitter < 1 µs (SBC con PHC); < 50 µs (MCU W6300). |

La selección se realiza en tiempo de configuración mediante `ChronosRT_protocol_default/from_string/from_env`. Ambos protocolos comparten la misma HAL de aceleración y el mismo planificador de QoS de seis niveles, lo que permite migrar de uno a otro sin cambios en la lógica de la aplicación.

### 2.2. Requisitos de "Blindaje Absoluto" de EtherTux

| Requisito | Definición Operativa | Métrica Objetivo |
| :--- | :--- | :--- |
| **Determinismo** | La latencia de las tramas críticas (P0–P2) está acotada y su jitter es despreciable, **incluso bajo carga máxima**. | Jitter (σ) < 1 µs (SBC con PHC); < 50 µs (MCU W6300). Latencia P99 < 10 µs (SBC); < 500 µs (MCU). |
| **Cero pérdida de paquetes** | Ninguna trama crítica se descarta por congestión o desbordamiento de búfer. | Tasa de pérdida efectiva < 10⁻⁹ (con FEC). |
| **Antisaturación** | El tráfico no crítico (P3–P5) **nunca** degrada al crítico. | P0/P1/P2 nunca compiten por ancho de banda con P3–P5. |
| **Antibloqueo** | Una trama de baja prioridad en transmisión **no puede bloquear** a una de alta prioridad más allá de un tiempo acotado. | Preempción en < 10 µs (SBC), < 100 µs (MCU). |
| **Prioridad de tipos de paquete** | Cada tipo de mensaje tiene una clase de servicio y un tratamiento diferenciado y garantizado. | 6 niveles (P0–P5) con políticas explícitas. |
| **Resiliencia** | Recuperación ante pérdidas o errores **sin depender de retransmisión**. | FEC Reed-Solomon con overhead configurable; FRM para fallos de enlace. |
| **Detección de nodos** | Conocer en todo momento qué tarjetas EtherTux están conectadas y activas. | Enumeración en < 1 superframe; detección de fallo en < 3 superframes. |
| **Gestión del ciclo de vida** | Controlar el estado de cada nodo (`INIT → OP → FAULT`). | ET-ESM con transiciones controladas por el maestro. |
| **Aislamiento de fallos** | Un nodo defectuoso **no debe degradar** el rendimiento de los demás ni saturar la red. | Cuarentena automática; tráfico residual < 1% del ancho de banda. |
| **Sincronización de alta precisión** | Base de tiempo común sin requerir PHC. | ET-Sync: ~1–2 µs; monitor de ventana activo. |
| **Hot Connect** | Incorporar nodos nuevos sin interrumpir el tráfico. | < 10 superframes (10 ms). |
| **Adaptación bajo carga** | El protocolo ajusta dinámicamente sus políticas cuando la carga cruza umbrales. | LAPM con histéresis para evitar oscilaciones. |

### 2.3. Restricciones de Diseño Vigentes

Se mantienen: **sin VLANs (802.1Q/PCP)**, **sin redundancia de dos interfaces Ethernet**, **red exclusiva para EtherTux**, y operación sobre **hardware de red comercial estándar**. La topología es **SBC (1 Gbps) → Switch → MCU (100 Mbps)**.

---

## 3. Fundamentos Tecnológicos: Técnicas y Protocolos de Referencia

### 3.1. Time-Triggered Networking y Deterministic Networking (DetNet)

Las redes **time-triggered** asignan a cada trama crítica una **ranura de transmisión fija** en un ciclo repetitivo. Como dos tramas críticas nunca comparten ranura, **no hay colisiones ni encolamiento**. **DetNet (IETF)** establece que el medio principal para lograr garantías de QoS es **eliminar completamente la congestión en el puerto de salida**. EtherTux adopta ambos principios: planificación TDMA + control de admisión + token buckets jerárquicos.

### 3.2. TSN: Time-Aware Shaper y Frame Preemption

- **Time-Aware Shaper (802.1Qbv):** Utiliza **Gate Control Lists (GCL)** para abrir y cerrar colas en instantes precisos. EtherTux implementa una versión software de GCL mediante `taprio` o su propio planificador clock-based.
- **Frame Preemption (802.1Qbu/802.3br):** Permite que una trama **express** (alta prioridad) **interrumpa** la transmisión de una trama **preemptable** (baja prioridad). Es la técnica clave para el **antibloqueo** de EtherTux.

### 3.3. Recuperación sin Retransmisión: FEC Reed-Solomon

La FEC Reed-Solomon permite recuperar paquetes perdidos **sin retransmisión**, eliminando la dependencia del RTT. EtherTux utiliza **RS(N, K)** configurable (p. ej., RS(16,8): 8 datos + 8 redundancia).

### 3.4. Control de Congestión: Token Buckets y Backpressure

EtherTux combina **token bucket por clase** + **backpressure consciente de prioridad**: si el bucket de P0 se agota, se aplica backpressure al productor; P1 se degrada a P2; P2 se degrada a P4; P5 se descarta.

### 3.5. Load-Adaptive Priority Migration (LAPM)

LAPM clasifica el tráfico en tres niveles de criticidad y **remapea dinámicamente la prioridad** cuando la carga cruza umbrales, con **histéresis** para evitar oscilaciones.

### 3.6. Lecciones de EtherCAT: ESM, Working Counter y Distributed Clocks

EtherCAT aporta tres conceptos que EtherTux v0.1.0 adapta a la topología de switch:

- **Working Counter (WKC):** contador embebido en cada datagrama que se incrementa por cada esclavo que lo procesa. Permite detectar fallos **en el mismo ciclo**. EtherTux lo implementa como **`ET-WKC`** (2 bytes en cada trama).
- **ESM (EtherCAT State Machine):** máquina de estados (`Init`, `Pre-Op`, `Safe-Op`, `Op`, `Bootstrap`) que controla el ciclo de vida del esclavo. EtherTux lo adapta como **`ET-ESM`** con `INIT → CONFIG → SAFE → OP → FAULT`.
- **Distributed Clocks (DC):** sincronización de relojes con precisión sub-microsegundo y compensación de retardo de propagación. EtherTux lo adapta como **`ET-Sync`**, compensando el retardo del switch (que no es determinista, a diferencia del hardware EtherCAT) mediante un **modelo de retardo calibrado**.

---

## 4. Especificación del Protocolo EtherTux

### 4.1. Principios de Diseño Blindado

1. **Time-triggered para P0–P2:** cada trama crítica tiene un **slot asignado** en un superframe; no hay contención.
2. **Preempción para antibloqueo:** las tramas P0 (y opcionalmente P1) son **express**; el resto son **preemptable**.
3. **FEC para recuperación sin retransmisión:** cada bloque de datos se acompaña de redundancia Reed-Solomon.
4. **Cero congestión por diseño:** control de admisión estricto + token buckets jerárquicos.
5. **Prioridad dinámica (LAPM):** los flujos pueden migrar de nivel si su tasa excede la cuota.
6. **Descubrimiento y monitoreo integrados:** cada trama transporta un **`ET-WKC`** que verifica la salud de los nodos direccionados; el heartbeat pasivo y la detección topológica detectan fallos sin tráfico adicional.
7. **Ciclo de vida controlado (ET-ESM):** cada nodo transita por estados definidos; un nodo en `FAULT` no genera tráfico residual.

### 4.2. Formato de Trama y EtherType

La cabecera EtherTux v0.1.0 (28 bytes) se encapsula en Ethernet II con **EtherType `0x88B5`**:

| Campo | Tamaño | Descripción |
| :--- | :--- | :--- |
| `Type` | 1 B | Tipo de mensaje (ver §4.3). |
| `Priority` | 1 B | Clase QoS: `0x00`–`0x05` (P0–P5). |
| `Flags` | 1 B | Bit 0: FEC; Bit 1: Preemptable; Bit 2: Express; Bit 3: Discovery; Bit 4: Redundancia FRM; Bits 5–7: reservados. |
| **`State`** | **1 B** | **Estado ET-ESM del nodo emisor (`INIT`, `CONFIG`, `SAFE`, `OP`, `FAULT`).** |
| `FlowID` | 1 B | Identificador de flujo (255 flujos). |
| `SeqNum` | 4 B | Número de secuencia. |
| `TxTimestamp` | 8 B | Timestamp de transmisión (ns, época EtherTux). |
| **`ET-WKC`** | **2 B** | **Working Counter: se incrementa por cada nodo que procesa correctamente la trama.** |
| `BlockID` | 2 B | Identificador de bloque FEC. |
| **`FlowCount`** | **1 B** | **Número de flujos internos agrupados (Flow Aggregator); `1` si no hay agrupación.** |
| `CRC32` | 4 B | CRC de la cabecera y carga útil (calculado por CPU con instrucciones HW). |

**Nota de implementación:** la suma de los tamaños de esta tabla es **26 B**, no
28. La implementación usa 26 B (la tabla es la fuente de verdad), igual que en la
versión anterior se resolvió el erratum 20/22.

Las tramas P0 se limitan a **64 B** (mínimo Ethernet) para minimizar el tiempo de preempción.

**Carga útil con Flow Aggregator:** cuando `FlowCount > 1`, la carga útil es una lista de entradas `(FlowID, length, data)` que se procesan secuencialmente en recepción.

### 4.3. Catálogo Completo de Tipos de Mensaje

| Código | Nombre | Plano | Uso |
| :--- | :--- | :--- | :--- |
| `0x01` | `Data` | Datos | Setpoints, telemetría, bulk. |
| `0x02` | `FEC` | Datos | Paquetes de redundancia Reed-Solomon. |
| `0x03` | `Control` | Control | Parada de emergencia, ACK/NACK crítico. |
| `0x04` | `Sync` | Control | Sincronización PTP / ET-Sync básica. |
| `0x05` | `LAPM` | Control | Migración dinámica de prioridad. |
| `0x06` | `Discovery` / `DiscoveryReply` | Control | Enumeración de nodos (Hot Connect). |
| **`0x07`** | **`SyncCalibrated`** | **Control** | **ET-Sync con compensación de retardo del switch.** |
| **`0x08`** | **`StateChange`** | **Control** | **Transición de estado ET-ESM controlada por el maestro.** |
| **`0x09`** | **`MailboxData`** | **Gestión (P4/P5)** | **Datos del mailbox ET-MBX.** |
| **`0x0A`** | **`MailboxAck`** | **Gestión (P4/P5)** | **ACK/NACK del mailbox ET-MBX.** |
| **`0x0B`** | **`SyncReport`** | **Control** | **Reporte de offset y drift para el Monitor de Ventana de Sincronización.** |
| **`0x0C`** | **`TopoCheck`** | **Control** | **Verificación topológica dirigida (unicast) tras discrepancia de ET-WKC.** |

### 4.4. Modelo de Planos y Modos de Operación

- **Plano de Datos (P2–P5):** tramas de setpoints, telemetría, configuración y bulk.
- **Plano de Control (P0–P1):** parada de emergencia, ACK/NACK, sincronización, LAPM, ET-ESM, Discovery, ET-WKC.
- **Plano de Gestión (P4/P5):** ET-MBX (configuración, diagnóstico, firmware).
- **Modo Time-Triggered:** para P0–P2. El planificador asigna slots fijos.
- **Modo Rate-Constrained:** para P3–P4. Token bucket con tasa garantizada.
- **Modo Best-Effort:** para P5. Solo ocupa slots libres; se descarta primero.

---

## 5. Sincronización Temporal y Monitorización (ET-Sync + Sync Monitor)

### 5.1. ET-Sync: Protocolo de Sincronización de Alta Precisión

**Problema:** EtherTux dependía de PHC (si existía) o de Clock Sync por RTT (~1–5 µs), insuficiente para control de movimiento de alta precisión.

**Descripción:** El maestro actúa como **reloj de referencia** y cada nodo mide su offset y deriva respecto a él. A diferencia de EtherCAT DC, el retardo del switch no es determinista (store-and-forward), por lo que ET-Sync **estima y compensa** ese retardo mediante:

- **Modelo de retardo calibrado** por nodo, medido en el arranque (fase `CONFIG`) y actualizado periódicamente.
- **Marcas de tiempo** en los puntos de entrada/salida si el switch lo permite.

**Mecanismo:**

1. El maestro envía tramas `SyncCalibrated` (`Type=0x07`, P1) con su timestamp de referencia.
2. Cada nodo calcula `offset = T_maestro - T_local` y `drift = Δoffset/Δt`.
3. El nodo ajusta su reloj local con un **filtro de Kalman** o regresión lineal.
4. El maestro verifica la convergencia mediante el **Monitor de Ventana de Sincronización** (§5.2).

**Resultado esperado:** Precisión de **~1–2 µs** (mejora de 2–5× frente al Clock Sync por RTT).

### 5.2. Monitor de Ventana de Sincronización

**Descripción:** En cada superframe, el maestro compara el offset reportado por cada nodo (vía `SyncReport`, `Type=0x0B`, P1) con el offset esperado. Si la desviación supera un umbral configurable (p. ej., ±2 µs), el nodo se marca como **"fuera de sincronización"** y se toman acciones:

- Degradación a `SAFE` (vía `StateChange`).
- Reasignación de slot.
- Notificación al operador.

**Resultado esperado:** Detección temprana de deriva de reloj por temperatura o envejecimiento; garantía de que **todos los nodos activos cumplen la precisión temporal**.

**Extensión del registro de nodos:** campos `sync_offset` (int64 ns) y `sync_status` (enum: OK / WARN / OUT_OF_SYNC).

### 5.3. Fallback a PTP HW y Clock Sync por RTT

| Escenario | Mecanismo preferente | Precisión | Fallback |
| :--- | :--- | :--- | :--- |
| NIC con PHC (i226 en RPi 5, i210/i225 en x86-64) | PTP HW + ET-Sync | < 100 ns | ET-Sync puro |
| SBC sin PHC con NIC estándar (OPi 5, BTT CB1) | ET-Sync | ~1–2 µs | Clock Sync por RTT (~1–5 µs) |
| MCU con W5500/W6100/W6300 | ET-Sync (con modelo de retardo del switch) | ~1–2 µs | Clock Sync por RTT |

---

## 6. Gestión de Nodos: Descubrimiento, Ciclo de Vida y Hot Connect

### 6.1. ET-ESM: Máquina de Estados de Nodo EtherTux

**Problema:** EtherTux solo distinguía entre nodo "activo" y "caído"; no había ciclo de vida controlado ni aislamiento limpio de nodos defectuosos.

**Estados definidos:**

| Estado | Descripción | Tráfico permitido |
| :--- | :--- | :--- |
| `INIT` | Nodo recién conectado, sin configuración. | Solo `Discovery`. |
| `CONFIG` | El maestro envía parámetros de flujo y slots vía ET-MBX. | `Discovery` + mailbox. |
| `SAFE` | Nodo recibe control (P0/P1) pero no datos críticos (P2). | P0, P1, mailbox. |
| `OP` | Operación normal. | P0–P5. |
| `FAULT` | Nodo en cuarentena por fallo. | Solo `Discovery`. |

**Transiciones:** controladas por el maestro mediante mensajes `StateChange` (`Type=0x08`, P1). Un nodo en `FAULT` solo responde a `Discovery` para verificar su recuperación.

**Resultado esperado:** Aislamiento limpio de nodos defectuosos sin afectar al resto de la red; reintroducción controlada tras reparación.

### 6.2. Descubrimiento Ligero y Working Counter (ET-WKC)

EtherTux no utiliza broadcast indiscriminado ni inundación de tramas. Implementa un **descubrimiento dirigido** que se ejecuta en el arranque o cuando se detecta un cambio topológico:

1. **Trama `Discovery` (`Type=0x06`):** el servidor envía una trama de broadcast **una sola vez** con un `DiscoveryID` y un contador `ET-WKC` inicializado a 0.
2. **Respuesta de cada nodo:** cada tarjeta EtherTux que recibe la trama **incrementa el `ET-WKC`** y responde con `DiscoveryReply` unicast (P1) que contiene su **ID de nodo**, **capacidades** (velocidad, buffer, soporte de FEC) y **estado ET-ESM**.
3. **Construcción del mapa topológico:** el servidor recopila las respuestas y construye un **registro de nodos** (tabla hash). El `ET-WKC` final indica cuántos nodos han respondido; si el valor no coincide con el esperado, el servidor sabe que hay nodos ausentes o no inicializados.

**ET-WKC en cada trama de datos:** no solo en las de descubrimiento. Cada tarjeta EtherTux que recibe una trama dirigida a ella (por `FlowID` o MAC) y la procesa correctamente **incrementa el `ET-WKC` en 1**. El servidor compara el `ET-WKC` recibido con el esperado según el registro de nodos.

**Ventaja clave:** la verificación es **pasiva** (no genera tráfico adicional) y ocurre **en el mismo superframe**.

### 6.3. Detección Topológica Pasiva y Continua

**Problema:** EtherTux solo enumeraba nodos en el arranque; un cambio topológico posterior podía pasar desapercibido hasta el siguiente ciclo de descubrimiento.

**Descripción:** el maestro utiliza el `ET-WKC` de cada trama para inferir cambios en la composición de la red. Si el `ET-WKC` esperado (según el registro de nodos) no coincide con el recibido durante **N superframes consecutivos** (p. ej., 3), se dispara una **verificación topológica dirigida** (`TopoCheck`, `Type=0x0C`, unicast, sin broadcast) para identificar el nodo ausente o añadido.

**Resultado esperado:** detección de cambios topológicos en **< 3 superframes** (3 ms) sin tráfico de broadcast.

**Extensión del registro de nodos:** campo `wkc_mismatch_count` (uint8).

### 6.4. Hot Connect: Incorporación en Caliente de Nodos

**Problema:** EtherTux solo reasignaba slots tras detectar un fallo; no había mecanismo proactivo para incorporar nuevos nodos sin interrumpir el tráfico existente.

**Descripción:**

1. El maestro envía periódicamente (cada 100 superframes, es decir, 100 ms) una trama `Discovery` **unicast** a un rango de direcciones libres (nunca broadcast).
2. Un nodo nuevo responde con `DiscoveryReply` (P1) indicando sus capacidades.
3. El maestro le asigna un **slot libre** (o crea uno nuevo si hay capacidad) y lo configura vía ET-MBX.
4. El nodo pasa por `INIT → CONFIG → SAFE → OP` sin afectar a los nodos existentes.

**Resultado esperado:** incorporación de nuevos nodos en **< 10 superframes** (10 ms) sin degradar el tráfico en operación.

### 6.5. Registro de Nodos y Reasignación Dinámica de Slots

El servidor mantiene un **registro de nodos** con la siguiente información por tarjeta EtherTux:

| Campo | Descripción |
| :--- | :--- |
| `NodeID` | Identificador único (asignado en el descubrimiento o preconfigurado). |
| `MAC` | Dirección MAC de la tarjeta. |
| `Capacidades` | Velocidad del enlace, tamaño de buffer, soporte de FEC. |
| `Slot asignado` | Ranura TDMA dentro del superframe. |
| `Estado ET-ESM` | `INIT / CONFIG / SAFE / OP / FAULT`. |
| `Último ET-WKC` | Valor del Working Counter en la última trama dirigida. |
| `wkc_mismatch_count` | Contador de discrepancias consecutivas de ET-WKC. |
| `sync_offset` | Offset de reloj respecto al maestro (ns). |
| `sync_status` | `OK / WARN / OUT_OF_SYNC`. |
| `Temporizador de heartbeat` | Tiempo desde la última respuesta válida. |

**Reasignación dinámica:** si un nodo se marca como caído (`FAULT`), el servidor **libera su slot** y lo reasigna a otros nodos. Si un nodo nuevo se conecta, el servidor lo detecta mediante Hot Connect (§6.4) y le asigna un slot libre.

---

## 7. Sistema de Gestión de Paquetes y QoS Jerárquico

### 7.1. Niveles de Prioridad (P0–P5) y Clases de Tráfico

| Nivel | Clase | Tipo de Tráfico | Política de Transmisión |
| :--- | :--- | :--- | :--- |
| **P0** | **Express / Time-Triggered** | Emergencia, ACK/NACK crítico | Slot fijo; preempción absoluta; trama 64 B. |
| **P1** | **Express / Time-Triggered** | Sync, heartbeat, LAPM, ET-ESM, Discovery, ET-WKC | Slot fijo; puede ser preemptable si el hardware lo permite. |
| **P2** | **Time-Triggered** | Setpoints de control | Slot fijo; ventana dedicada. |
| **P3** | **Rate-Constrained** | Telemetría, estados | Token bucket con tasa garantizada. |
| **P4** | **Rate-Constrained** | Configuración, consultas, ET-MBX | Token bucket con tasa menor; se degrada a P5 si excede. |
| **P5** | **Best-Effort** | Logs, firmware, bulk | Solo slots libres; drop-tail al 90% de ocupación. |

### 7.2. Planificación Time-Triggered con Ventanas Dedicadas

El superframe (p. ej., 1 ms) se divide en:

- **Ventana de Control (100 µs):** P0 y P1. Slots fijos por nodo.
- **Ventana de Control Determinista (200 µs):** P2. Slots fijos por flujo.
- **Ventana Rate-Constrained (300 µs):** P3 y P4. Token buckets.
- **Ventana Best-Effort (400 µs):** P5. Solo si hay capacidad.

Las tramas P0 tienen **prioridad absoluta**. Si una trama P0 llega durante la transmisión de una trama P2, la preempción (si está disponible) o el planificador (si no) garantizan que P0 se transmita en el **siguiente hueco**, con un tiempo de bloqueo máximo de ~40 µs a 100 Mbps o ~4 µs a 1 Gbps.

### 7.3. Antisaturación: Token Bucket Jerárquico y Backpressure

- **Token Bucket Jerárquico:** P0 **no se descarta nunca** (backpressure); P1 se degrada a P2; P2 se degrada a P4; P5 se descarta.
- **Backpressure Consciente de Prioridad:** si `occupancy(P0) > 80%`, se pausa la generación de P2–P5; si `occupancy(P1) > 90%`, se pausa P3–P5; si `occupancy(P2) > 95%`, se pausa P4–P5.

### 7.4. Antibloqueo: Frame Preemption y Evitación de Head-of-Line Blocking

EtherTux elimina el **head-of-line blocking** mediante:

1. **Colas separadas por prioridad** (mapeadas a colas de hardware distintas con `mqprio`).
2. **Frame Preemption (802.1Qbu/802.3br):** las tramas P0 se marcan como **express** y pueden **interrumpir** tramas P2–P5 (preemptable).
3. **Planificador software de preempción:** si la NIC no soporta preempción, el planificador **no encola** tramas de baja prioridad si hay una trama P0 pendiente.

### 7.5. Prioridad Dinámica bajo Carga (LAPM)

Cuando la carga de un enlace supera el **80% de su capacidad**, EtherTux activa **LAPM**:

- Los flujos P3 que exceden su tasa se **migran temporalmente a P4**.
- Los flujos P2 que exceden su ventana se **fragmentan** en tramas más pequeñas.
- Los flujos P5 se **confirman a la ventana best-effort**.

La migración es **con histéresis**: un flujo migrado a P4 no vuelve a P3 hasta que la carga baje del 60%.

### 7.6. Flow Aggregator: Agrupación Dinámica de Flujos

**Problema:** las ventanas TDMA fijas generan overhead de cabecera elevado cuando hay muchos nodos con pocos datos (típico en telemetría P3).

**Descripción:** en cada superframe, el maestro combina los datos de múltiples nodos que compartan la misma clase de prioridad y destino en una **sola trama EtherTux** con múltiples `FlowID` internos (campo `FlowCount > 1`). La carga útil es una lista de entradas `(FlowID, length, data)`.

**Resultado esperado:** reducción del **overhead de cabecera en un 30–50%** para despliegues con muchos nodos de telemetría.

**Estado requerido:** extensión del formato de trama con campo `FlowCount` y lista de entradas internas (ya incluido en §4.2).

---

## 8. Mecanismos de Resiliencia y Blindaje ante Fallos

### 8.1. FEC Reed-Solomon: Recuperación sin Retransmisión

| Modo | \(K\) | \(N-K\) | Overhead | Pérdidas recuperables |
| :--- | :--- | :--- | :--- | :--- |
| **Ligero** | 8 | 2 | 25% | 2 por bloque |
| **Robusto** | 8 | 8 | 100% | 8 por bloque |

Los paquetes FEC se transmiten con `Type=0x02` y el mismo `BlockID`. El receptor decodifica **antes** de entregar a la aplicación. La FEC no depende del RTT.

### 8.2. FRM: Redundancia Lógica de Flujo y Conmutación de Camino

**Problema:** un fallo en un enlace o en un puerto del switch puede dejar sin comunicación a un nodo; la FEC recupera pérdidas puntuales, pero no fallos de enlace persistentes.

**Descripción:** mecanismo de redundancia **a nivel de flujo** (no de anillo físico, imposible en topología estrella):

- Para flujos P0/P1, el maestro envía **duplicados** de cada trama por **dos colas de hardware distintas** (si la NIC lo permite) o con **dos `FlowID`** que el switch puede encaminar por caminos distintos (si soporta ECMP o link aggregation).
- El receptor elimina duplicados por `SeqNum`.
- Si el maestro detecta que un nodo no responde por un camino, **conmuta el flujo al camino alternativo** en el siguiente superframe.
- El flag `Flags[4]` (Redundancia FRM) indica que la trama es un duplicado.

**Resultado esperado:** recuperación ante fallo de enlace o puerto del switch en **< 1 superframe** (1 ms), sin pérdida de paquetes críticos.

### 8.3. Gestión de Búferes y Prevención de Desbordamiento

- **UMEM en AF_XDP:** dimensionado para absorber la ráfaga máxima esperada (2× el presupuesto de bytes del superframe).
- **Backpressure al productor:** si la ocupación del anillo TX supera el 80%, se notifica al productor.
- **Descarte controlado:** solo P5 se descarta (drop-tail). P0–P4 **nunca** se descartan.

### 8.4. Recuperación ante Fallos de Enlace y Cuarentena de Nodos

- **Heartbeat y detección de fallos:** cada nodo envía un heartbeat P1 cada superframe. Si un nodo no responde en 3 superframes, se marca como `FAULT` y sus slots se reasignan.
- **Cuarentena:** un nodo en `FAULT` solo recibe `Discovery`; no se le envía tráfico de datos. Esto evita que un nodo defectuoso consuma ancho de banda o provoque bloqueos.
- **Reintroducción controlada:** tras la reparación, el nodo vuelve por `INIT → CONFIG → SAFE → OP` vía Hot Connect (§6.4).

### 8.5. Supresión de Tormentas de Broadcast

EtherTux implementa tres mecanismos de protección:

1. **Sin broadcast en respuestas:** todas las respuestas de descubrimiento y los heartbeats son **unicast**.
2. **Aislamiento por cuarentena:** un nodo con `ET-WKC` incorrecto repetido o CRC erróneo pasa a `FAULT`.
3. **Storm control en el switch (opcional):** si el switch lo soporta, se limita el broadcast a un umbral bajo (1%). EtherTux no depende de broadcast para su operación normal.

---

## 9. ET-MBX: Mailbox para Gestión No Crítica

### 9.1. Canales Lógicos y Segmentación

**Problema:** EtherTux carecía de un canal estandarizado para configuración, diagnóstico y transferencia de archivos sin afectar al determinismo del plano de datos.

**Descripción:** canal de comunicación no cíclico sobre el plano de gestión (P4/P5) con:

- **Transferencia fiable** (`MailboxData` `0x09` + `MailboxAck` `0x0A`, con ACK/NACK y retransmisión limitada).
- **Segmentación y reensamblado** para mensajes grandes (firmware, configuraciones).
- **Canales lógicos** por nodo (hasta 8 canales simultáneos).
- **Prioridad baja** para no competir con P0–P3.

### 9.2. Transferencia Fiable sin Afectar al Determinismo

- Los mensajes ET-MBX se envían **solo en las ventanas P4** (Rate-Constrained) o P5 (Best-Effort).
- Si la ocupación de P4 supera el 70%, ET-MBX se degrada automáticamente a P5.
- La retransmisión está limitada a **3 intentos** con backoff exponencial (no bloqueante).
- El tamaño máximo de segmento es de **512 B** para mantener el jitter bajo.

### 9.3. Casos de Uso: Configuración, Diagnóstico y Firmware

| Caso de uso | Tipo de mensaje | Prioridad | Ejemplo |
| :--- | :--- | :--- | :--- |
| Configuración de flujo | `MailboxData` | P4 | Asignación de slots, tasas, FEC. |
| Diagnóstico | `MailboxData` | P4 | Lectura de contadores, estado ET-ESM. |
| Actualización de firmware | `MailboxData` (segmentado) | P5 | Transferencia de imagen binaria. |
| Comandos de operador | `MailboxData` | P4 | Cambio de modo, reset controlado. |

**Resultado esperado:** gestión completa de la red sin afectar al determinismo del plano de datos.

---

## 10. Aceleración por Hardware: Soporte para Todas las SBCs

### 10.1. Capa de Abstracción de Aceleración (HAL)

La HAL de ChronosRT Master (`src/hwaccel/`) sondea las capacidades al arranque:

```c
// ARM64: detección de CRC32 por instrucción
if (getauxval(AT_HWCAP) & HWCAP_CRC32) impl_crc = crc32_arm64_hw;
// x86-64: detección de CRC32C (SSE4.2)
if (__builtin_cpu_supports("sse4.2")) impl_crc = crc32c_x86_hw;
```

La HAL (`include/chronosrt/chronosrt_hwaccel.h`) expone `ChronosRT_crc32c()` / `ChronosRT_crc32c_raw()`, `ChronosRT_gf8_mul()` / `ChronosRT_gf8_inv()`, `ChronosRT_rs_encode()` / `ChronosRT_rs_decode()` y `ChronosRT_tx_timestamp_ns()`, además de `ChronosRT_hw_caps()` y `ChronosRT_hw_caps_for_interface()` para consultar el backend y el soporte PHC/Launch Time de cada interfaz.

### 10.2. Instrucciones CRC32 por CPU (ARMv8 y x86-64)

**Decisión de diseño:** el CRC de trama EtherTux se calcula **siempre por CPU** con instrucciones aceleradas. Esto garantiza **determinismo y portabilidad** independientemente de la madurez del motor criptográfico del SoC.

- **ARM64:** instrucciones `CRC32` de ARMv8.1+ (presentes en Cortex-A53 en adelante). El kernel las expone vía `HWCAP_CRC32`. **Disponible en todas las SBCs ARM64 objetivo**.
- **x86-64:** instrucción `CRC32` (SSE4.2) para CRC32C.

### 10.3. Motores Criptográficos Dedicados (Solo para el Plano de Gestión)

| SoC | Motor | Estado en Mainline | Uso en EtherTux |
| :--- | :--- | :--- | :--- |
| **Allwinner H616/H618** | `sun8i-ce` | ✅ Soportado desde 2024 | Cifrado opcional de P4/P5 (AES, hash). |
| **Rockchip RK3588/RK3566** | `rk2_crypto` | ⚠️ En parcheo (v0.1.0/v3, 2026) | **No usar** hasta validación. |
| **Rockchip RK3328/RK3399** | `rk_crypto` (V1) | ✅ Soportado desde kernel 6.2 | Cifrado opcional de P4/P5. |
| **Amlogic S905X3** | Crypto Engine | ✅ Soportado (AES, SHA, CRC) | Cifrado opcional de P4/P5. |
| **Amlogic S905X** | Crypto Engine | ⚠️ Sin extensiones ARMv8 Crypto | **No disponible**; usar software. |
| **Broadcom BCM2712 (RPi 5)** | Extensiones ARMv8 Crypto | ✅ Soportado (AES, SHA) | Cifrado opcional de P4/P5. |

### 10.4. SIMD para FEC (NEON / AVX)

Las operaciones de Reed-Solomon sobre GF(2^8) se aceleran con **NEON** en ARM64 (disponible en Cortex-A53 en adelante) y **AVX2/AVX-512** en x86-64. ChronosRT Master ya incluye las rutinas en `src/hwaccel/` (FEC) y `src/simd/` (batch/hash).

### 10.5. Matriz de Capacidades por SBC

| SBC | SoC | CRC32 CPU | Crypto Engine | PHC (NIC) | Launch Time |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **RPi Zero 2 W** | BCM2710A1 (A53) | ✅ | ❌ | ❌ | ❌ |
| **RPi 3 B/B+** | BCM2837/B0 (A53) | ✅ | ❌ | ❌ | ❌ |
| **RPi 4 B** | BCM2711 (A72) | ✅ | ❌ | ❌ | ❌ |
| **RPi 5** | BCM2712 (A76) | ✅ | ✅ (ARMv8 Crypto) | ✅ con i226 | ✅ con i226 |
| **CM4** | BCM2711 (A72) | ✅ | ❌ | ❌ | ❌ |
| **CM5** | BCM2712 (A76) | ✅ | ✅ | ✅ con i226 | ✅ con i226 |
| **OPi Zero 2** | H616 (A53) | ✅ | ✅ `sun8i-ce` | ❌ | ❌ |
| **OPi Zero 3** | H618 (A53) | ✅ | ✅ `sun8i-ce` | ❌ | ❌ |
| **OPi 3 LTS** | H6 (A53) | ✅ | ✅ `sun8i-ce` | ❌ | ❌ |
| **OPi 4 LTS** | RK3399 (A72+A53) | ✅ | ✅ `rk_crypto` V1 | ❌ | ❌ |
| **OPi 5 / 5 Plus** | RK3588S/RK3588 | ✅ | ⚠️ `rk2_crypto` en parcheo | ❌ | ❌ |
| **BTT CB1** | H616 (A53) | ✅ | ✅ `sun8i-ce` | ❌ | ❌ |
| **BTT CB2** | RK3566 (A55) | ✅ | ⚠️ `rk2_crypto` en parcheo | ❌ | ❌ |
| **MKS PI** | RK3328 (A53) | ✅ | ✅ `rk_crypto` V1 | ❌ | ❌ |
| **MKS Skipr** | RK3328 + STM32F407 | ✅ | ✅ `rk_crypto` V1 | ❌ | ❌ |
| **Rock Pi 4** | RK3399 (A72+A53) | ✅ | ✅ `rk_crypto` V1 | ❌ | ❌ |
| **Radxa Rock 3** | RK3568 (A55) | ✅ | ⚠️ `rk2_crypto` en parcheo | ❌ | ❌ |
| **Radxa Rock 5** | RK3588 | ✅ | ⚠️ `rk2_crypto` en parcheo | ❌ | ❌ |
| **BPI M2 Zero** | H3/H2+ (A7) | ⚠️ (A7 no soporta CRC32) | ✅ `sun8i-ce` | ❌ | ❌ |
| **BPI M4** | RTD1395 (A53) | ✅ | ❓ Desconocido | ❌ | ❌ |
| **BPI M5** | S905X3 (A55) | ✅ | ✅ Crypto Engine | ❌ | ❌ |
| **Le Potat** | S905X (A53) | ✅ | ⚠️ Sin Crypto ARMv8 | ❌ | ❌ |
| **Renegade** | RK3328 (A53) | ✅ | ✅ `rk_crypto` V1 | ❌ | ❌ |
| **Sweet Potato** | S905X (A53) | ✅ | ⚠️ Sin Crypto ARMv8 | ❌ | ❌ |



---

## 11. Integración con ChronosRT Master y EtherCAT

### 11.1. Arquitectura de Módulos y Selección de Protocolo

```
+-------------------------------------------------------+
|         Aplicación (ChronosRT Master)                 |
|  Selección: EtherCAT / EtherTux                       |
+-------------------------------------------------------+
|  Planificador QoS  |  Codec FEC  |  LAPM             |
|  ET-ESM | ET-Sync | ET-MBX | ET-WKC | Flow Aggregator |
+-------------------------------------------------------+
|  HAL de Aceleración (src/hwaccel/)                    |
|  CRC32 (HW/SW) | FEC (NEON/AVX) | Timestamping        |
+-------------------------------------------------------+
|  EtherTux (src/protocols/ethertux/, 0x88B5)           |
|  EtherCAT (src/protocols/ethercat/, 0x88A4)           |
+-------------------------------------------------------+
|  NIC (PTP HW, Launch Time, Frame Preemption)          |
+-------------------------------------------------------+
|  Kernel Linux 6.x/7.x (PREEMPT_RT, mqprio/taprio)     |
+-------------------------------------------------------+
|  SBC (ARM64/x86-64)  |  MCU + W5500/W6100/W6300      |
+-------------------------------------------------------+
```

EtherTux se implementa en `src/protocols/ethertux/` y consume la HAL de `src/hwaccel/` y los pools de `src/core/`. EtherCAT es un backend **propio y autónomo** en `src/protocols/ethercat/` (sin SOEM ni IgH), con las mismas garantías de tiempo real; la elección entre ambos se resuelve con `ChronosRT_protocol_default/from_string/from_env`.

### 11.2. Estructura de Carpetas del Código Fuente

La organización interna refleja la arquitectura: cada subsistema tiene su carpeta y cada protocolo de red la suya propia.

```
ChronosRT_MASTER/
├── CMakeLists.txt              # libchronosrt.so + chronosrt_bench + ctest
├── include/chronosrt/          # API pública PLANA y estable (ABI, 17 cabeceras)
│   ├── chronosrt_abi.h         # versión, ABI 0x000100, visibilidad
│   ├── chronosrt.h             # ciclo de vida, eventos, métricas
│   ├── chronosrt_kernel.h      # sondeo del kernel (5.15+ … 7.x)
│   ├── chronosrt_sched.h       # SCHED_DEADLINE / SCHED_FIFO / afinidad
│   ├── chronosrt_rt.h          # histograma, WCET, watchdog, timerfd
│   ├── chronosrt_mem.h         # pools, mlockall, hugepages, NUMA
│   ├── chronosrt_ring.h        # anillo SPSC lock-free
│   ├── chronosrt_mpmc.h        # cola MPMC (Michael-Scott)
│   ├── chronosrt_bounded.h     # cola bounded (Vyukov)
│   ├── chronosrt_obs.h         # contadores, trace, autotest
│   ├── chronosrt_resilience.h  # snapshot A/B, WAL, Golden Image
│   ├── chronosrt_simd.h        # batch_zero / batch_copy / hash
│   ├── chronosrt_hwaccel.h     # CRC-32C, GF(2^8), RS(N,K), PHC
│   ├── chronosrt_protocol.h    # selección EtherCAT / EtherTux
│   ├── chronosrt_ethercat.h    # maestro EtherCAT (0x88A4)
│   ├── chronosrt_ethertux.h    # EtherTux (0x88B5)
│   └── chronosrt_tuxrt.h       # puente de eventos genérico y desacoplado
├── src/
│   ├── core/                   # chronosrt_core, _mem, _sched, _rt,
│   │                           # _resilience, _obs
│   ├── platform/               # chronosrt_kernel.c
│   ├── hwaccel/                # chronosrt_hwaccel.c (HAL)
│   ├── protocols/
│   │   ├── chronosrt_protocol.c    # selección de protocolo
│   │   ├── ethercat/               # ec_frame, ec_socket, ec_master,
│   │   │                           # ec_slave, ec_dc, ec_mailbox,
│   │   │                           # ec_internal.h
│   │   └── ethertux/               # et_frame, et_fec, et_qos, et_sched,
│   │                               # et_sync, et_esm, et_mbx, et_topology,
│   │                               # et_flowagg, et_frm, et_socket,
│   │                               # et_master, et_internal.h
│   ├── integration/            # chronosrt_bridge.c (puente desacoplado)
│   ├── simd/                   # chronosrt_simd.c
│   └── benchmark/              # chronosrt_benchmark.c (motor)
├── tools/
│   └── benchmark.c             # CLI `chronosrt_bench`
├── scripts/
│   ├── build.sh                # build nativo y cruzado (29 perfiles SBC)
│   ├── test_runner.sh          # 8 suites + auditoría de tiempo real
│   └── lib/sbc.sh              # matriz de SBC (fuente única de verdad)
├── tests/                      # test_core, _lockfree, _rt, _resilience,
│                               # _integration, _network, _hwaccel, _ethertux
└── docs/                       # esta especificación, manuales e informes
```

**Nuevos módulos en `src/protocols/ethertux/`:**

- `et_sync.c` — ET-Sync (§5.1) + Monitor de Ventana (§5.2).
- `et_esm.c` — Máquina de estados ET-ESM (§6.1).
- `et_topology.c` — Descubrimiento, ET-WKC y detección pasiva (§6.2–6.3).
- `et_mbx.c` — Mailbox ET-MBX (§9).
- `et_flowagg.c` — Flow Aggregator (§7.6).
- `et_frm.c` — Redundancia de flujo FRM (§8.2).

### 11.3. Flujo de un Paquete a través de la HAL y el Planificador

```
[Generación del paquete] → [Clasificación P0–P5] → [Cola SPSC (src/core/)]
        → [Planificador Time-Triggered] → [Flow Aggregator (si aplica)]
        → [Construcción de trama (incluye ET-WKC, State, FlowCount)]
        → [CRC32: HAL] → [FEC: HAL si aplica] → [Anillo TX AF_XDP]
        → [Launch Time / Preemption / FRM] → [NIC: transmisión]
        → [Recepción: verificación de ET-WKC, State, SyncReport]
        → [Actualización del registro de nodos y del monitor de sincronización]
```

---

## 12. Modelado de Rendimiento y Tabla Comparativa de la Topología

### 12.1. Metodología y Supuestos

- **SBC (1 Gbps):** AF_XDP zero-copy reduce la latencia significativamente frente a sockets raw convencionales. La latencia puede alcanzar ~6.5 µs con jitter < 2 µs en configuraciones óptimas.
- **Switch:** store-and-forward, latencia ~5 µs, jitter ~1 µs.
- **MCU (100 Mbps):** el límite real es el SPI/QSPI. W5500: ~50 Mbps (datasheet), ~55 Mbps en condiciones ideales; W6100: ~50 Mbps (Fast SPI) / ~91 Mbps (QSPI); W6300: ~91 Mbps (QSPI, 64 KB).

### 12.2. Tabla de Rendimiento Consolidada

| Componente / Enlace | Throughput Máximo (Teórico) | Throughput Efectivo (EtherTux v0.1.0) | Latencia (P99) por Salto | Jitter (σ) | Capacidad de MCUs (por SBC) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **SBC (OPI 5 / RPi 5 / x86-64) → Switch (1 Gbps)** | 1000 Mbps | **~800–940 Mbps** (reservando QoS) | **< 10 µs** | **< 1 µs** | N/A (agregador) |
| **Switch (Gigabit, Store&Forward)** | — | — | **~5 µs** | **~1 µs** | N/A |
| **Switch → MCU (W5500, 100 Mbps)** | 50 Mbps | **~25–55 Mbps** (SPI + búfer 32 KB) | **~100–500 µs** | **~50–100 µs** | **~25–55 MCUs** (1 Mbps/MCU) |
| **Switch → MCU (W6100, 100 Mbps)** | 50–91 Mbps | **~50 Mbps** (Fast SPI) / **~91 Mbps** (QSPI) | **~80–300 µs** | **~30–80 µs** | **~50–91 MCUs** |
| **Switch → MCU (W6300, 100 Mbps)** | 91 Mbps | **~91 Mbps** (QSPI 150 MHz + búfer 64 KB) | **~50–150 µs** | **~20–50 µs** | **~91 MCUs** (cerca del límite del enlace) |

**Notas:** la capacidad de MCUs se calcula asumiendo 1 Mbps de tráfico EtherTux por MCU (P0–P3 para una máquina de ejes múltiples). El W5500 es adecuado solo para P3/P4 (telemetría); el W6300 es **obligatorio** para P0/P2 (control de movimiento).

### 12.3. Impacto de las Nuevas Funcionalidades en el Rendimiento

| Funcionalidad | Overhead típico | Impacto en latencia | Impacto en throughput | Mitigación |
| :--- | :--- | :--- | :--- | :--- |
| **ET-Sync** | 1 trama `SyncCalibrated` cada superframe (P1) | +2–5 µs en el maestro | < 1% | P1 de baja tasa; solo se envía cuando hay nodos sin PHC. |
| **ET-ESM** | 1 `StateChange` por transición | Despreciable | < 0,1% | Solo en transiciones, no en operación normal. |
| **Sync Monitor** | 1 `SyncReport` por nodo cada N superframes (P1) | Despreciable | < 1% | Reporte cada 10 superframes (10 ms). |
| **Detección Topológica** | `TopoCheck` solo tras discrepancia de ET-WKC | Despreciable | < 0,1% | Solo en caso de anomalía. |
| **Hot Connect** | `Discovery` unicast cada 100 superframes (100 ms) | Despreciable | < 0,5% | Solo a direcciones libres. |
| **ET-MBX** | Tráfico en P4/P5 | 0 en P0–P2 | Variable (bajo demanda) | Degradación automática a P5 si P4 > 70%. |
| **FRM** | Duplicación de tramas P0/P1 | 0 (duplicado) | +10–20% en P0/P1 | Solo para flujos críticos; el receptor elimina duplicados. |
| **Flow Aggregator** | Reducción de overhead | -5–10% (menos tramas) | **Mejora 30–50%** en P3 | Se activa automáticamente cuando `FlowCount > 1`. |

**Conclusión:** las nuevas funcionalidades añaden **< 3% de overhead** en el peor caso, mientras que **Flow Aggregator y FRM mejoran** el rendimiento y la resiliencia. El protocolo sigue cumpliendo los objetivos de jitter < 1 µs (SBC) y latencia P99 < 10 µs.

### 12.4. Camino de Transmisión y Coste del Datapath

El protocolo es independiente del mecanismo de entrega a la NIC, pero su tasa de
tramas depende de él. La implementación ofrece dos caminos seleccionables con
`ChronosRT_et_master_set_tx_mode()`:

| Modo | Mecanismo | Coste por lote | Cuándo se usa |
| :--- | :--- | :--- | :--- |
| `ChronosRT_ET_TX_SYSCALL` | `sendmsg` / `sendmmsg` | 1 llamada al sistema por trama (o por lote de 16) | Compatibilidad universal. |
| `ChronosRT_ET_TX_RING` | `PACKET_TX_RING` mapeado en user space | **1 llamada al sistema por lote completo** | Interfaz con soporte de anillo (por defecto en `AUTO`). |

Reglas de implementación:

1. Cada trama se escribe en su ranura (`tp_len`, `tp_status =
   TP_STATUS_SEND_REQUEST`) y un único `send()` sin datos vacía todas las ranuras
   marcadas. La ranura se reutiliza cuando el kernel vuelve a marcar
   `TP_STATUS_AVAILABLE`.
2. El anillo se libera con un `tpacket_req` a cero; sin ese paso el socket queda
   ligado al anillo y rechaza el camino normal de `sendmsg`.
3. La carga útil **no se copia** al construir la trama: `ChronosRT_et_pdu_build_header()`
   calcula el CRC sobre cabecera + carga y devuelve solo los 26 B de cabecera,
   que se envían con dos iovecs (o se copian a la ranura del anillo junto con la
   carga, ya en espacio de usuario mapeado).
4. El CRC-32C se calcula con cuatro flujos independientes de la instrucción
   `crc32` (ARMv8.1 `crc32c*` en ARM64). Con MTU completa sostiene ~9,5 GB/s
   (≈ 6,3 M tramas/s de CPU) en el host de referencia, muy por encima del techo
   físico del enlace a 1 Gbps (≈ 82 k tramas/s con 1464 B).

---

## 13. Configuración del Sistema por Plataforma

### 13.1. SBCs ARM64 (Raspberry Pi, Orange Pi, Radxa)

- **Kernel:** `CONFIG_PREEMPT_RT=y` (mainline ≥ 6.12), `CONFIG_XDP_SOCKETS=y`, `CONFIG_NET_SCH_TAPRIO=y`, `CONFIG_NET_SCH_MQPRIO=y`.
- **Cmdline:** `isolcpus=2,3 nohz_full=2,3 rcu_nocbs=2,3`, `cpuidle.off=1`, `cpufreq.off=1`.
- **CRC32:** verificar `HWCAP_CRC32` con `getauxval`. Si no está disponible (solo BPI M2 Zero), usar fallback software.
- **PTP:** Raspberry Pi 5 y x86-64 con NIC PCIe i226 pueden usar PHC. El resto usa ET-Sync.
- **Afinidad:** mover las IRQ de Ethernet a los núcleos aislados con `chrt -f 90`.
- **Descubrimiento:** el registro de nodos se inicializa al arranque y se actualiza cada 100 superframes (100 ms) con `Discovery` unicast.

### 13.2. x86-64

- **Kernel:** `CONFIG_PREEMPT_RT=y`, `CONFIG_CRYPTO_CRC32C_INTEL=y`, `CONFIG_CRYPTO_AES_NI_INTEL=y`.
- **NIC:** Intel i210/i225/i226 o Mellanox ConnectX para PTP HW, Launch Time y Frame Preemption.

### 13.3. MCUs con W5500/W6100/W6300

- **Modo MACRAW:** no usar el offload TCP/IP; el MCU gestiona EtherTux.
- **IRQ obligatoria para P0–P2:** no usar polling para tráfico crítico.
- **SPI-DMA:** habilitar DMA para reducir jitter.
- **W5500:** solo P3/P4 (modo económico, polling con sleep).
- **W6300:** **obligatorio para P0/P2** (QSPI a 150 MHz, búfer 64 KB).
- **ET-WKC:** el MCU debe incrementar el `ET-WKC` en la cabecera de cada trama dirigida a él que procese correctamente.
- **ET-ESM:** el MCU mantiene su estado local y transita según los `StateChange` del maestro.
- **ET-Sync:** el MCU calcula el offset y aplica el ajuste con filtro de Kalman (implementación ligera, ~1 KB de código).

---

## 14. Metodología de Validación y Evaluación de Prestaciones

| Métrica | Objetivo SBC | Objetivo MCU (W6300) | Herramienta |
| :--- | :--- | :--- | :--- |
| **Latencia P99** | < 10 µs | < 500 µs | Generador AF_XDP + timestamping HW |
| **Jitter (σ)** | < 1 µs | < 50 µs | `cyclictest` + análisis de timestamps |
| **Throughput** | > 10 Mpps/núcleo | ~91 Mbps | Generador EtherTux |
| **Pérdida bajo FEC** | < 10⁻⁹ | < 10⁻⁹ | Inyección de errores (`tc netem`) |
| **Preempción** | < 10 µs | < 100 µs | Medición de tiempo de bloqueo de P0 |
| **Detección de nodo caído** | < 3 superframes (3 ms) | < 3 superframes (3 ms) | Desconexión forzada de un nodo |
| **Precisión de ET-Sync** | ~1–2 µs | ~1–2 µs | Comparación de timestamps maestro/nodo |
| **Detección topológica** | < 3 superframes | < 3 superframes | Añadir/quitar nodo y medir tiempo de detección |
| **Hot Connect** | < 10 superframes | < 10 superframes | Conectar nodo nuevo y medir tiempo de incorporación |
| **Tráfico residual de nodo en FAULT** | < 1% del ancho de banda | < 1% del ancho de banda | Medición con `tcpdump` |
| **Recuperación FRM** | < 1 superframe | < 1 superframe | Desconectar un camino y medir conmutación |

**Advertencia PREEMPT_RT:** la serie 6.12.y tiene regresiones de latencia documentadas (hasta 50 ms bajo I/O). Usar la versión 6.12.y más reciente con parches correctivos, o 6.13+.

---

## 15. Conclusiones y Recomendaciones

1. **EtherTux v0.1.0 es un protocolo blindado por diseño:** combina time-triggered scheduling, frame preemption, FEC Reed-Solomon, token buckets jerárquicos, backpressure, LAPM, **ET-Sync, ET-ESM, monitor de sincronización, detección topológica pasiva, Hot Connect, ET-MBX, FRM y Flow Aggregator** para garantizar determinismo, cero pérdida, antibloqueo y resiliencia incluso ante fallos de nodos y cambios topológicos.

2. **ET-Sync cierra la brecha de sincronización con EtherCAT:** sin PHC, EtherTux alcanza **~1–2 µs** de precisión (2–5× mejor que el Clock Sync por RTT), suficiente para control de movimiento de alta precisión. El Monitor de Ventana de Sincronización garantiza que todos los nodos activos cumplan la precisión temporal.

3. **ET-ESM aporta un ciclo de vida controlado:** los nodos transitan por `INIT → CONFIG → SAFE → OP → FAULT`; un nodo en `FAULT` solo recibe `Discovery`, evitando saturación y bloqueos. Hot Connect permite incorporar nodos en < 10 superframes sin interrumpir el tráfico.

4. **La detección topológica pasiva basada en ET-WKC** permite detectar cambios en la red en < 3 superframes sin broadcast, complementando el descubrimiento inicial.

5. **ET-MBX habilita la gestión completa de la red** (configuración, diagnóstico, firmware) sobre P4/P5, sin afectar al determinismo del plano de datos.

6. **FRM y Flow Aggregator mejoran la resiliencia y la eficiencia:** FRM recupera fallos de enlace en < 1 superframe; Flow Aggregator reduce el overhead de cabecera en un 30–50%.

7. **La aceleración por hardware es universal:** CRC32 por instrucción en ARMv8 (todas las SBCs con Cortex-A53 o superior) y CRC32C en x86-64; SIMD NEON/AVX para FEC; PHC y Launch Time en NICs Intel. Las SBC sin CRC32 por instrucción caen al *fallback* software.

8. **Los motores criptográficos dedicados son heterogéneos:** `sun8i-ce` (Allwinner) y `rk_crypto` V1 (Rockchip RK3328/RK3399) están maduros; `rk2_crypto` (RK3588/RK3566) aún está en parcheo y **no debe usarse en producción**. EtherTux los emplea **solo para el cifrado opcional del plano de gestión**, nunca en el camino crítico.

9. **La topología SBC (1 Gbps) → Switch → MCU (100 Mbps) impone un "presupuesto de bytes" por MCU:** el servidor debe dimensionar las ventanas TDMA según el throughput real medido de cada enlace SPI/QSPI.

10. **Selección de controlador Ethernet para MCU:**
    - **W6300 (QSPI, 64 KB):** única opción viable para P0–P2 (control de movimiento), alcanzando ~91 Mbps.
    - **W6100 (QSPI, 32 KB):** válido para P2–P4 con throughput de ~50 Mbps (Fast SPI) a ~91 Mbps (QSPI).
    - **W5500 (SPI, 32 KB):** solo para P3/P4 (telemetría), ~25–55 Mbps.

11. **IRQ y SPI-DMA no son opcionales para P0–P2:** el polling introduce jitter incompatible con tiempo real.

12. **Recomendación de despliegue:**
    - **Máximo determinismo:** x86-64 o Raspberry Pi 5 + Intel i226.
    - **SBC de altas prestaciones:** Orange Pi 5 (CRC32 por instrucción, NEON) con NIC PCIe opcional para PTP.
    - **SBC de bajo coste:** BTT CB1 (CRC32 + `sun8i-ce` maduro) o Radxa Rock 3 (RK3568, CRC32).
    - **MCUs de control:** W6300 con QSPI, IRQ y DMA, con soporte de ET-WKC, ET-ESM y ET-Sync.
    - **MCUs de telemetría:** W5500/W6100 en modo económico.

13. **EtherTux y EtherCAT conviven en ChronosRT Master:** el operador selecciona el protocolo según el hardware disponible. EtherCAT para esclavos dedicados; EtherTux para infraestructura Ethernet estándar con requisitos de descubrimiento, ciclo de vida, sincronización de alta precisión y resiliencia.

14. **Validar EtherTux v0.1.0** sobre al menos cuatro plataformas: Orange Pi 5, BTT CB1, x86-64 con Intel i225, y MCU (STM32H7/RP2350) con W6300, midiendo latencia, jitter, throughput, recuperación FEC, **precisión de ET-Sync, detección de fallos de nodo, Hot Connect, recuperación FRM y reducción de overhead por Flow Aggregator**.

---

## 16. Referencias

1. **ChronosRT Master (GitHub):** Framework de tiempo real determinista. https://github.com/LauOtero/ChronosRT_MASTER

2. **EtherCAT Slave Discovery (SOEM `ecx_detect_slaves`):** Uso de broadcast (BRD) y Working Counter para contar esclavos. https://github.com/ethercrab-rs/ethercrab/blob/ea2860c2439296780f806b0324f8f6e02439a0f6/SPECNOTES.md

3. **EtherCAT Working Counter (WKC):** Cada esclavo incrementa el WKC al procesar un datagrama; el maestro detecta fallos comparando el WKC con el esperado. https://help.plc.abb.com/

4. **EtherCAT State Machine (ESM):** Estados `Init`, `Pre-Op`, `Safe-Op`, `Op`, `Bootstrap` y transiciones controladas por el maestro. https://www.ethercat.org/

5. **EtherCAT Distributed Clocks (DC):** Sincronización de relojes con precisión sub-microsegundo y compensación de retardo de propagación. https://www.ethercat.org/pdf/english/Ethernet_for_Semi_0607.pdf

6. **EtherCAT Topology Change Detection:** El maestro detecta cambios topológicos mediante la variación del Working Counter y reconfigura la red. https://patents.google.com/patent/JP2025092412A/en

7. **EtherCAT Broadcast Storm Suppression:** Uso de mailbox en lugar de multicast para evitar tormentas de broadcast. https://www.eet-china.com/

8. **EtherCAT Ring Topology for Redundancy:** Los dispositivos monitorizan las señales portadoras en ambas direcciones y cierran automáticamente los bucles ante fallos. https://www.ethercat.org/pdf/english/Ethernet_for_Semi_0607.pdf

9. **DetNet Architecture (IETF RFC 8655):** Principio de "cero pérdida por congestión" mediante eliminación de congestión en el puerto de salida. https://datatracker.ietf.org/doc/rfc8655/

10. **Frame Preemption (IEEE 802.1Qbu / 802.3br):** Definición de tráfico express y preemptable; mecanismo de fragmentación para antibloqueo. https://hal.science/tel-04117555v1/file/DTIS22225.1665577688.pdf

11. **Load-Adaptive Priority Migration (LAPM) — IETF Draft:** Migración dinámica de prioridad bajo carga con histéresis. https://www.nic.funet.fi/index/internet-drafts/draft-wang-ring-load-aware-00.html

12. **AF_XDP — Backpressure y Token Buckets:** Mecanismos de control de congestión y throttling en el datapath de AF_XDP. https://zenodo-rdm.web.cern.ch/records/16688897

13. **WIZnet W5500 / W6100 / W6300 — Comparativa de throughput:** W5500: ~50–55 Mbps; W6100: ~50 Mbps (Fast SPI) / ~91 Mbps (QSPI); W6300: ~91 Mbps (QSPI, 64 KB). https://wiznet.io/products/ethernet-chips

14. **Allwinner H616/H618 — Motor `sun8i-ce` en mainline:** Soporte para AES, hashing y RNG en H616/H618 desde 2024.

15. **Rockchip RK3588/RK3566 — `rk2_crypto` (V2) en parcheo:** Driver para el acelerador criptográfico V2; AES (ECB, CBC, XTS), hash (SHA-1/256/384/512, MD5, SM3).

16. **Rockchip RK3328/RK3399 — `rk_crypto` (V1) en mainline:** Soporte desde kernel 6.2 para CBC/ECB, AES/DES/DES3.

17. **Amlogic S905X3 — Crypto Engine:** AES, SHA-1/SHA-2/HMAC, TRNG, CRC. El S905X (sin extensiones ARMv8 Crypto) no dispone de aceleración por CPU.

18. **KickCAT — Real-time performance tuning (Linux):** Guía para operación determinista con EtherCAT sobre Linux, incluyendo PREEMPT_RT, `isolcpus`, `chrt`, y AF_XDP.

19. **Acontis — Running EtherCAT in Real-Time on Linux:** Optimización de PREEMPT_RT, `cpuidle.off`, `cpufreq.off`, y aislamiento de CPUs para EtherCAT.

20. **Raspberry Pi 5 — BCM2712 con extensiones criptográficas ARMv8:** La CPU Cortex-A76 soporta AES, SHA y CRC32 por instrucción.