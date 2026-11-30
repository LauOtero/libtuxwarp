# Protocolo de control `tuxrtd`

**Contrato binario estable entre el daemon `tuxrtd` y sus clientes
(`libtuxrtd`, `libtuxwarp`, herramientas de operador).**

Definido en [`include/tuxrtd/tuxrtd_proto.h`](../include/tuxrtd/tuxrtd_proto.h).

---

## 1. Principios de diseño

- **Transporte:** socket de dominio Unix `SOCK_STREAM` (local, sin red).
- **Mensaje POD de tamaño fijo:** `tuxrtd_msg_t`. El *framing* consiste en **un
  único `write`/`read` de exactamente `sizeof(tuxrtd_msg_t)` = 680 bytes**. No hay
  longitudes variables ni delimitadores: el parseo es `O(1)`.
- **Sin punteros:** el mensaje es copiable por valor y seguro entre espacios de
  direcciones. El daemon **nunca** confía en punteros del cliente.
- **Sin asignación dinámica:** ni al codificar ni al validar (acotado por campos
  fijos).
- **Credenciales por el kernel:** el daemon obtiene UID/PID del socket
  (`SO_PEERCRED` en Linux, `LOCAL_PEERPID` + `getpeereid` en macOS). El campo
  `pid` del mensaje es **informativo**, no una autoridad.
- **Versionado explícito:** `magic` + `version` permiten rechazar mensajes de
  otra versión o basura.

> **Compatibilidad.** Este archivo se replica en `libtuxwarp` como
> `include/platform/tuxrtd_proto.h`. **Ambas copias deben compartir
> `TUXRTD_PROTO_VERSION`.** Al añadir comandos o campos, incremente la versión y
> actualice las dos copias.

---

## 2. Constantes

| Constante | Valor | Significado |
|-----------|-------|-------------|
| `TUXRTD_PROTO_MAGIC` | `0x54585244` | `'T''X''R''D'` (little-endian). |
| `TUXRTD_PROTO_VERSION` | `1` | Versión actual del protocolo. |
| `TUXRTD_MAX_CPUS` | `128` | Capacidad de `cpus[]` y máximo de CPUs. |
| `TUXRTD_TEXT_LEN` | `128` | Longitud del texto de diagnóstico. |
| `TUXRTD_SOCKET_PATH_DEFAULT` | `/run/tuxrtd.sock` | Ruta primaria. |
| `TUXRTD_SOCKET_PATH_ALT` | `/var/run/tuxrtd.sock` | Alternativa. |
| `TUXRTD_SOCKET_PATH_USER` | `/tmp/tuxrtd.sock` | Sin privilegios. |

El daemon publica en la **primera** ruta en la que pueda hacer `bind`; los
clientes prueban en el mismo orden.

---

## 3. Estructura del mensaje

```c
typedef struct {
    uint32_t magic;                   /* TUXRTD_PROTO_MAGIC                  */
    uint16_t version;                 /* TUXRTD_PROTO_VERSION                */
    uint16_t cmd;                     /* tuxrtd_cmd_t                        */
    uint32_t seq;                     /* id de transacción (eco en resp.)    */
    int32_t  status;                  /* tuxrtd_err_t (0 = OK)               */
    uint32_t profile;                 /* tuxrtd_profile_t solicitado/activo  */
    uint32_t session;                 /* id de lease asignado (respuestas)   */
    uint32_t flags;                   /* TUXRTD_FLAG_*                       */
    int32_t  pid;                     /* informativo: PID del cliente        */
    uint32_t state;                   /* tuxrtd_state_t (respuestas)         */
    uint32_t n_cpus;                  /* nº de elementos válidos en cpus[]   */
    uint32_t cpus[TUXRTD_MAX_CPUS];   /* CPUs solicitadas (vacío = auto)     */
    char     text[TUXRTD_TEXT_LEN];   /* diagnóstico legible (NUL-term.)     */
} tuxrtd_msg_t;                       /* sizeof == 680 bytes                 */
```

**Disposición:** todos los campos están alineados a 4 bytes, sin *padding*
implícito (4+2+2+4+…), y el tamaño total es 680 bytes (múltiplo de 4). La
secuencia `magic`/`version`/`cmd` ocupa los primeros 8 bytes.

---

## 4. Comandos (`cmd`)

| Valor | Nombre | Dirección | Efecto |
|-------|--------|-----------|--------|
| 1 | `TUXRTD_CMD_HELLO` | cliente→daemon | Handshake: verifica versión. **No** cambia estado. |
| 2 | `TUXRTD_CMD_ACQUIRE` | cliente→daemon | Crea un *lease* de perfil (activa configuración). |
| 3 | `TUXRTD_CMD_RELEASE` | cliente→daemon | Libera el *lease* de esta conexión. |
| 4 | `TUXRTD_CMD_STATUS` | cliente→daemon | Consulta el estado agregado. |
| 5 | `TUXRTD_CMD_PING` | cliente→daemon | *Liveness*, sin efectos. |
| 6 | `TUXRTD_CMD_SHUTDOWN` | cliente→daemon | Orden administrativa (sólo root): restaurar y salir. |
| 128 | `TUXRTD_RSP_OK` | daemon→cliente | Operación completada (`status = 0`). |
| 129 | `TUXRTD_RSP_ERROR` | daemon→cliente | Operación fallida (`status = tuxrtd_err_t`). |
| 130 | `TUXRTD_RSP_STATUS` | daemon→cliente | Respuesta a `STATUS` (campo `text` con resumen). |

---

## 5. Perfiles (`profile`)

| Valor | Nombre | Efecto |
|-------|--------|--------|
| 0 | `TUXRTD_PROFILE_NONE` | Sin cambios: kernel en estado normal. |
| 1 | `TUXRTD_PROFILE_LOW_LATENCY` | Latencia mínima: cpuset aislado + IRQ + governor + C-states (+ THP en el backend). |
| 2 | `TUXRTD_PROFILE_THROUGHPUT` | Máximo caudal: cpuset aislado + IRQ, sin forzar latencia. |

En `ACQUIRE`, un `profile = 0` se interpreta como `LOW_LATENCY`. Cualquier otro
valor es `TUXRTD_E_INVALID`.

---

## 6. Estado agregado (`state`)

| Valor | Nombre | Significado |
|-------|--------|-------------|
| 0 | `TUXRTD_STATE_OFF` | Ninguna configuración activa (kernel normal). |
| 1 | `TUXRTD_STATE_OK` | Configuración aplicada en su máximo disponible. |
| 2 | `TUXRTD_STATE_DEGRADED` | Aplicada parcialmente (faltan permisos o *features*). |

---

## 7. Errores (`status`)

| Valor | Nombre | Significado |
|-------|--------|-------------|
| 0 | `TUXRTD_OK` | Sin error. |
| −1 | `TUXRTD_E_PROTO` | Mensaje corrupto (magic/estructura). |
| −2 | `TUXRTD_E_VERSION` | Versión de protocolo incompatible. |
| −3 | `TUXRTD_E_INVALID` | Parámetros inválidos. |
| −4 | `TUXRTD_E_NOTSUP` | Operación no soportada en esta plataforma. |
| −5 | `TUXRTD_E_PERM` | Faltan privilegios/capacidades. |
| −6 | `TUXRTD_E_BUSY` | Recurso ocupado (p. ej. tabla de leases llena). |
| −7 | `TUXRTD_E_IO` | Error de E/S. |
| −8 | `TUXRTD_E_NOTFOUND` | No existe lease/sesión. |
| −9 | `TUXRTD_E_INTERNAL` | Fallo interno del daemon. |

---

## 8. Banderas (`flags`)

| Valor | Nombre | Significado |
|-------|--------|-------------|
| `0x0000` | `TUXRTD_FLAG_NONE` | Sin banderas. |
| `0x0001` | `TUXRTD_FLAG_FORCE` | Re-aplicar aunque el perfil ya esté activo. |

---

## 9. Secuencias de transacción

Toda transacción sigue el patrón **1 petición → 1 respuesta**:

```
   cliente                                   daemon
      │  ── tuxrtd_msg_t (cmd=ACQUIRE) ──▶     │
      │  ◀── tuxrtd_msg_t (cmd=RSP_OK)   ──     │
```

### 9.1 `HELLO`

Petición con `cmd = HELLO`. Respuesta `RSP_OK` con `state` actual. Sirve para
verificar la versión antes de operar.

### 9.2 `ACQUIRE`

Petición: `profile` (1 o 2), `flags`, `n_cpus` y `cpus[]` (vacío ⇒ automático).
Respuesta `RSP_OK` con:

- `session`: id del lease asignado (> 0).
- `profile`, `state`, `n_cpus`, `cpus[]`: estado agregado tras aplicar.
- `text`: detalle legible (p. ej. `cgroup=isolated irq=214 governor=performance …`).

Errores posibles: `TUXRTD_E_INVALID` (perfil inválido), `TUXRTD_E_BUSY` (tabla
llena).

### 9.3 `RELEASE`

Petición con `cmd = RELEASE`. Elimina el lease de la conexión y responde `RSP_OK`
con el `state` resultante. Es **idempotente**: liberar sin lease previo es un
no-op aceptado.

### 9.4 `STATUS`

Respuesta `RSP_STATUS` con:

- `state`, `profile`, `n_cpus`, `cpus[]`.
- `seq`: se reutiliza como **número de leases activos**.
- `text`: resumen legible (p. ej. `kernel normal` o el detalle del backend).

### 9.5 `PING`

Respuesta `RSP_OK` sin más datos.

### 9.6 `SHUTDOWN`

Sólo si el UID del *peer* (obtenido del kernel) es `0`. El daemon responde
`RSP_OK`, **restaura** el kernel y termina. Si el *peer* no es root: `RSP_ERROR`
con `TUXRTD_E_PERM`.

---

## 10. Cierre y auto-restauración

No existe un comando «desconectar». El cliente simplemente **cierra el socket**.
El daemon lo detecta (`read()` = 0) y:

1. elimina el lease asociado a esa conexión;
2. ejecuta `reconcile()`; si ya no quedan leases, **restaura el kernel**.

Este mecanismo cubre también la **muerte anormal** del cliente (crash/SIGKILL),
garantizando que el sistema nunca quede con la configuración «pegada».

---

## 11. Helpers *inline* del protocolo

El encabezado ofrece utilidades sin estado ni asignación:

| Helper | Función |
|--------|---------|
| `tuxrtd_msg_init(m, cmd)` | Inicializa un mensaje con los valores por defecto. |
| `tuxrtd_msg_valid(m)` | Valida `magic`, `version` y `n_cpus ≤ MAX_CPUS`. |
| `tuxrtd_msg_set_text(m, s)` | Copia texto garantizando terminación NUL y sin desbordar. |

---

## 12. Reglas de evolución del protocolo

1. **Añadir** un comando o campo ⇒ **incrementar** `TUXRTD_PROTO_VERSION` y
   actualizar **ambas** copias del encabezado (daemon y `libtuxwarp`).
2. **Nunca** reinterpretar el significado de un valor existente (perfiles,
   estados, errores): los consumidores antiguos seguirían compilando pero
   obtendrían semántica distinta.
3. **Mantener** el mensaje como POD de tamaño fijo. Si el tamaño cambia, todos
   los clientes deben recompilarse contra la nueva versión.
