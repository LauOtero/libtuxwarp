# Arquitectura de `tuxrtd`

**Diseño interno del daemon de configuración dinámica de máximo rendimiento.**

Este documento describe cómo se organiza `tuxrtd` por dentro: los módulos, el
modelo de *leases*, la función de reconciliación, los *backends* de plataforma y
las garantías de determinismo. Para el contrato binario entre cliente y daemon
véase [`PROTOCOLO.md`](PROTOCOLO.md); para la guía rectora de rendimiento y
degradación, [`CONFIGURACION_RENDIMIENTO.md`](CONFIGURACION_RENDIMIENTO.md).

---

## 1. Visión general

`tuxrtd` es un proceso **privilegiado** que aplica y revierte, en caliente,
el aislamiento de núcleos y el ajuste del kernel que necesitan las cargas de
`libtuxwarp`. Su rasgo diferencial es que **la configuración es dinámica y
auto-reversible**: no se edita el gestor de arranque (`/boot`) y el kernel
**vuelve solo** a su funcionamiento normal cuando el último proceso que pidió la
configuración termina.

El daemon se divide en tres planos:

```
   ┌──────────────────────────────────────────────────────────────┐
   │  PLANO DE CONTROL (server.c)                                 │
   │  socket de dominio Unix · poll(2) · un hilo · sin bloqueo    │
   └───────────────┬──────────────────────────────────────────────┘
                   │ despacho de mensajes
   ┌───────────────▼──────────────────────────────────────────────┐
   │  PLANO DE POLÍTICA (registry.c + profile.c + discover.c)     │
   │  leases · agregación · construcción del "plan"               │
   └───────────────┬──────────────────────────────────────────────┘
                   │ plan (perfil + CPUs objetivo)
   ┌───────────────▼──────────────────────────────────────────────┐
   │  PLANO DE MECANISMO (backend_linux.c | backend_macos.c)      │
   │  sysfs/procfs · guardar estado previo · aplicar · restaurar  │
   └──────────────────────────────────────────────────────────────┘
```

La separación **política / mecanismo** es deliberada: la política decide *qué*
queremos (un perfil sobre un conjunto de CPUs), y el mecanismo decide *cómo* se
escribe en el kernel sin conocer la semántica de los perfiles.

---

## 2. Componentes (mapa de archivos)

| Archivo | Plano | Responsabilidad |
|---------|-------|-----------------|
| `src/daemon_main.c` | entrada | Argumentos, *daemonización*, arranque del servidor. |
| `src/server.c` / `server.h` | control | Bucle `poll(2)`, framing, despacho de comandos, auto-restauración. |
| `src/registry.c` / `registry.h` | política | Tabla de *leases* (tamaño fijo) y agregación de estado. |
| `src/profile.c` / `profile.h` | política | Construcción del *plan* (`tuxrtd_plan_t`) a partir del perfil. |
| `src/discover.c` / `discover.h` | política | Topología y capacidades (solo lectura). |
| `src/backend_linux.c` | mecanismo | cgroup v2 `cpuset`, IRQ, governor, C-states, THP. |
| `src/backend_macos.c` | mecanismo | Degradación documentada (XNU no aísla núcleos). |
| `src/client.c`, `src/io.c` | cliente | `libtuxrtd`: API pública para hablar con el daemon. |
| `src/log.c` | soporte | Logging estructurado (stderr / syslog). |
| `tools/tuxrtdctl.c` | herramienta | CLI de operación (`status`, `run`, `hold`, `shutdown`). |
| `include/tuxrtd/tuxrtd_proto.h` | contrato | Protocolo binario POD de tamaño fijo. |
| `include/tuxrtd/tuxrtd.h` | contrato | API pública del cliente (macro `TUXRTD_API`). |

---

## 3. El modelo de *leases* y la auto-restauración

El corazón del diseño es el **lease**: un permiso temporal, ligado a una
conexión, que mantiene viva la configuración.

- **Adquirir** (`TUXRTD_CMD_ACQUIRE`) crea un lease asociado al descriptor de la
  conexión. El daemon aplica el perfil y lo registra.
- **Coexistencia**: varios procesos pueden tener leases simultáneos. El estado
  agregado se calcula como el **perfil dominante** y la **unión de CPUs**
  (§4).
- **Liberar** (`TUXRTD_CMD_RELEASE`) elimina el lease de esa conexión sin cerrar
  el socket.
- **Desconexión** (cierre del socket, `read()` devuelve 0) o **muerte anormal**
  (crash/SIGKILL del cliente) también eliminan el lease: el kernel notifica el
  `EOF` y el daemon lo detecta en el bucle `poll(2)`.
- Cuando **el último** lease desaparece, el daemon invoca `reconcile()`, que a su
  vez llama a `tuxrtd_backend_restore()`: **el kernel recupera su estado normal**.

Por eso `tuxrtdctl` **no** ofrece una orden «on» que «quede puesta»: sería un
lease huérfano. En su lugar ofrece `run` (activa mientras corre un comando) y
`hold` (activa y espera una señal).

```
   cliente A ── acquire ──┐
   cliente B ── acquire ──┤   leases = 2  ⇒  perfil dominante + unión de CPUs
                          │                    (backend APPLY)
   cliente A ── EOF ──────┤   leases = 1  ⇒  se recalcula (reconcile)
                          │
   cliente B ── release ──┘   leases = 0  ⇒  backend RESTORE (kernel normal)
```

---

## 4. Reconciliación de estado (`reconcile()`)

`reconcile()` (en [server.c](../src/server.c)) es la única función que decide el
estado del sistema. Se invoca **tras cada cambio** en el conjunto de leases
(alta, baja, EOF, error de socket). Su lógica:

1. **Sin leases** → si había algo aplicado, `tuxrtd_backend_restore()`; estado
   `TUXRTD_STATE_OFF` y detalle `kernel normal`.
2. **Con leases** →
   a. `tuxrtd_registry_dominant_profile()` obtiene el perfil dominante
      (`LOW_LATENCY` «pesa» más que `THROUGHPUT`).
   b. `tuxrtd_registry_union_cpus()` calcula la unión de CPUs solicitadas.
   c. `tuxrtd_plan_build()` valida y normaliza el plan (si no hay CPUs
      explícitas, se resuelve la recomendación de topología).
   d. `tuxrtd_backend_apply()` aplica el plan y devuelve el estado efectivo
      (`OK` o `DEGRADED`) y un detalle legible.

Este diseño **idempotente** hace que el estado agregado sea siempre función pura
del conjunto de leases: no hay estado «pegado» que pueda quedar inconsistente.

> **Recursión acotada.** `reconcile()` no se llama a sí misma; el bucle del
> servidor la invoca una vez por evento. No hay recursión en ninguna ruta.

---

## 5. Planos de configuración aplicados

Un *plan* es la descripción inmutable de lo que hay que aplicar
(`tuxrtd_plan_t`: perfil + lista de CPUs). Los perfiles y sus efectos:

| Perfil | Mecanismos aplicados |
|--------|----------------------|
| `TUXRTD_PROFILE_LOW_LATENCY` | cgroup `cpuset` aislado + afinidad de IRQ + governor `performance` + bloqueo de C-states + THP `madvise` |
| `TUXRTD_PROFILE_THROUGHPUT`  | cgroup `cpuset` aislado + afinidad de IRQ (sin forzar latencia) |

El *backend* Linux, en orden, aplica:

1. **cgroup v2 `cpuset`** con partición `isolated` en `/sys/fs/cgroup/tuxrtd`
   (equivalente en caliente a `isolcpus=`). Habilita el controlador en la raíz,
   escribe `cpuset.cpus` y `cpuset.cpus.partition=isolated`. En kernels ≥ 6.5 usa
   además `cpuset.cpus.exclusive` (si no existe, no es fatal).
2. **Afinidad de IRQ**: barre `/proc/irq/0..1023/smp_affinity` y mueve cada IRQ que
   toque una CPU dedicada hacia las CPUs de *housekeeping*, guardando la máscara
   original.
3. **Governor**: pone `performance` en cada CPU y guarda el valor previo.
4. **C-states**: abre `/dev/cpu_dma_latency` y escribe `0`; el bloqueo persiste
   mientras el descriptor siga abierto.
5. **THP**: lee el token activo de `transparent_hugepage/enabled` (entre
   corchetes) y lo fija a `madvise`.

La restauración es **exacta y en orden inverso**: cierra el descriptor de
C-states, repone el governor por CPU, el THP, las máscaras de IRQ y, por último,
devuelve la partición a `member` y elimina el cgroup.

> **Estado previo.** El backend guarda internamente cada valor original para
> poder revertir *exactamente*. `dma_fd` se inicializa explícitamente a `-1`
> (no a `0`, que es `stdin`) para no confundir «sin abrir» con un descriptor
> válido.

---

## 6. Descubrimiento de topología (`discover.c`)

Todo el descubrimiento es de **solo lectura** y sin asignación dinámica:

- `tuxrtd_discover_online_cpus()` → `sysconf(_SC_NPROCESSORS_ONLN)`.
- `tuxrtd_discover_isolated_cpus()` → parsea `isolcpus=` de `/proc/cmdline`.
- `tuxrtd_discover_smt_siblings()` → lee `thread_siblings_list` en sysfs y
  devuelve el núcleo físico completo (CPU + hilos hermanos SMT). Sin sysfs
  devuelve `{cpu}`.
- `tuxrtd_discover_housekeeping_cpus()` → conjunto que **nunca** debe aislarse:
  el núcleo físico de **CPU0** (que por defecto atiende ratón, teclado y
  periféricos → aislarlo provoca cuelgues de periféricos) más las CPUs que hoy
  tienen afinidad de IRQ de dispositivo (barrido `/proc/irq/0..1023/smp_affinity`).
- `tuxrtd_discover_recommend(out, cap, n_cores)` → **se adapta al nº de cores**:
  1. Si el arranque ya aisló CPUs (`isolcpus=`), las respeta tal cual.
  2. Si no, elige hasta `n_cores` **núcleos físicos completos** (todos sus hilos
     SMT) partiendo de los índices más altos, **excluyendo siempre** el conjunto
     housekeeping. `n_cores == 0` usa `TUXRTD_RT_CORES_DEFAULT` (2: uno para
     libtuxwarp/EtherCAT y otro para el daemon de control `tuxrt`).
  3. Si el criterio de IRQ no deja núcleos elegibles, reintenta excluyendo
     únicamente el núcleo de CPU0 (nunca lo aísla).
- `tuxrtd_discover_cgroup_v2()` → comprueba el *magic* de cgroup v2 vía `statfs`.
- `tuxrtd_discover_cgroup_writable()` → comprueba escritura en
  `/sys/fs/cgroup/cgroup.controllers`.

> **Periféricos y aislamiento.** Aislar el núcleo que atiende las IRQ de ratón,
> teclado y demás periféricos puede colgar la entrada de usuario. Por eso el
> núcleo físico de CPU0 forma siempre parte de housekeeping y nunca se elige como
> CPU dedicada.

En plataformas sin estos nodos (Darwin) devuelve valores seguros (`0`) para que
el backend degrade de forma ordenada.

---

## 7. Backends de plataforma

Se compila **exactamente un** backend, seleccionado en CMake (`if(APPLE)`).
Ambos exponen el mismo contrato ([backend.h](../src/backend.h)):

```c
const char*      tuxrtd_backend_name(void);
tuxrtd_err_t     tuxrtd_backend_apply(const tuxrtd_plan_t*, tuxrtd_apply_result_t*);
tuxrtd_err_t     tuxrtd_backend_restore(tuxrtd_apply_result_t*);
int              tuxrtd_backend_is_active(void);
```

| Backend | Plataforma | Comportamiento |
|---------|------------|----------------|
| `backend_linux.c` | Linux (x86_64, arm64, riscv64) | Aislamiento completo (§5). |
| `backend_macos.c` | macOS (XNU) | **DEGRADED** documentado: XNU no aísla núcleos ni expulsa hilos. La política Mach de tiempo real (`THREAD_TIME_CONSTRAINT_POLICY`) la aplica cada cliente sobre sus propios hilos. |

`tuxrtd_backend_apply()` **no** es una ruta de tiempo real: es una operación de
arranque/parada cuyo WCET no acota el ciclo de control del cliente.

---

## 8. Determinismo y WCET

El daemon respeta las restricciones del proyecto de tiempo real determinista:

- **Cero asignación dinámica.** Todas las tablas son de tamaño fijo: conexiones
  (`TUXRTD_MAX_CLIENTS = 64`), *leases*, máscaras de CPU (`TUXRTD_MASK_WORDS`),
  lista de IRQ guardadas (`TUXRTD_IRQ_SAVE_MAX = 256`). No hay `malloc`/`free` en
  ninguna ruta.
- **Bucles acotados.** El barrido de IRQ se limita a `0..1023`; los bucles de CPU
  a `TUXRTD_MAX_CPUS = 128`; el parseo de listas de CPU tiene cota de sanidad
  (hasta 4095).
- **Sin recursión.** Ninguna función se llama a sí misma; `reconcile()` se invoca
  una vez por evento.
- **Sin bloqueo no acotado.** Los sockets son no bloqueantes; `send_all()` acota
  los reintentos por `EAGAIN` con `poll()` y un contador máximo.
- **Un solo hilo.** El bucle `poll(2)` sobre el socket de escucha y todas las
  conexiones evita toda sincronización y todo *data race*.

El *framing* es de **tamaño fijo** (`sizeof(tuxrtd_msg_t)`), lo que hace el
parseo `O(1)` y elimina las ambigüedades de longitud (ver
[`PROTOCOLO.md`](PROTOCOLO.md)).

---

## 9. Ciclo de vida del proceso

1. **Arranque** (`daemon_main.c`): interpreta argumentos, opcionalmente
   *daemoniza* (doble `fork` + `setsid`, redirige a `/dev/null`, abre `syslog`) y
   llama a `tuxrtd_server_run()`.
2. **Servidor** (`server.c`): instala manejadores de `SIGINT`/`SIGTERM` (parada
   limpia) e **ignora `SIGPIPE`**; crea el socket de escucha (probando
   `/run/tuxrtd.sock`, `/var/run/tuxrtd.sock`, `/tmp/tuxrtd.sock`), con permisos
   `0660`.
3. **Bucle**: `poll()` con *timeout* de 1 s; acepta conexiones, atiende mensajes,
   detecta `EOF`/errores y reconcilia.
4. **Salida** (señal, `SHUTDOWN` o *timeout* de inactividad): cierra conexiones,
   **restaura** si había configuración activa, elimina el socket y termina.

El *timeout* de inactividad (`--idle-timeout S`) sólo se dispara cuando **no hay
clientes conectados y no hay leases activos**; sirve para que un daemon lanzado
a demanda no quede residente indefinidamente.

---

## 10. Integración con `libtuxwarp`

`libtuxwarp` es **autocontenida** y **no enlaza** con `libtuxrtd`: replica el
protocolo en `include/platform/tuxrtd_proto.h` (ambas copias comparten
`TUXRTD_PROTO_VERSION`) y habla con el daemon por el mismo socket. El módulo
público es `platform/tuxrtd_client.h`, con atajos como
`tuxwarp_tuxrtd_max_performance()` y `tuxwarp_tuxrtd_restore_kernel()`.

Esta decisión evita introducir una dependencia de enlace entre dos bibliotecas
del ecosistema y permite que `libtuxwarp` siga siendo un único `.so` sin
dependencias externas.
