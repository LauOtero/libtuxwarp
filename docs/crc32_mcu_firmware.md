# CRC-32/IEEE 802.3 de la PDU EtherTux — Guía de firmware para MCUs

Este documento contiene **todo lo necesario** para implementar, en el firmware de
una MCU, el cálculo y la verificación del CRC de la PDU EtherTux. Está pensado
para que el nodo MCU:

1. **Valide** las tramas entrantes leyendo el campo `CRC32` de la cabecera, y
2. **Genere** el campo `CRC32` de las tramas salientes,

obteniendo **exactamente el mismo valor** que calcula la SBC/mini-PC con
`libtuxwarp` (`crc32()`, ver `docs/no/crc32c_soft.md`).

Objetivo de diseño: coste **~0 de CPU** aprovechando el **periférico CRC por
hardware** que incorpora la inmensa mayoría de MCUs, con una ruta software de
respaldo garantizada y **autotest obligatorio** antes de confiar en el hardware.

> **Nota de versión del protocolo.** El CRC de la PDU es **CRC-32/IEEE 802.3**
> («Ethernet/zlib»). Sustituyó al CRC-32C/Castagnoli, que ya **no** se usa en la
> PDU. El protocolo está en desarrollo: no hay que mantener compatibilidad con el
> CRC-32C antiguo.

---

## 1. Definición canónica (lo único que importa)

El campo `CRC32` es un **CRC-32/IEEE 802.3** estándar, con estos parámetros
(equivalentes a los de `zlib`, `gzip`, PNG, Ethernet/FCS):

| Parámetro | Valor |
| :--- | :--- |
| Nombre | CRC-32/IEEE 802.3 (a.k.a. CRC-32/ISO-HDLC, CRC-32/zlib) |
| Polinomio normal | `0x04C11DB7` (`x^32+x^26+x^23+x^22+x^16+x^12+x^11+x^10+x^8+x^7+x^5+x^4+x^2+x+1`) |
| Polinomio reflejado | `0xEDB88320` (= reflejo de `0x04C11DB7`) |
| `init` | `0xFFFFFFFF` |
| `xorout` | `0xFFFFFFFF` |
| `refin` | `true` (LSB-first) |
| `refout` | `true` |
| **Vector de prueba** | `crc32("123456789", 9) == 0xCBF43926` |
| Vector vacío | `crc32("", 0) == 0x00000000` |

**Contrato de oro:** cualquier implementación (hardware o software) debe producir
`0xCBF43926` para la cadena ASCII `"123456789"`. Si no lo hace, está mal
configurada. **Jamás** actives una ruta de hardware sin comprobar antes este
valor en tu MCU.

### 1.1 Algoritmo reflejado de referencia (bit a bit)

Es la definición formal del valor; todo lo demás (tablas, periférico) debe ser
equivalente a esto:

```c
/* CRC-32/IEEE 802.3, forma "raw"/encadenable. reg = estado del registro. */
static uint32_t crc32_ieee_update(uint32_t reg, const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        reg ^= (uint32_t)p[i];
        for (unsigned k = 0; k < 8u; k++) {
            /* Si el bit 0 es 1: (reg >> 1) ^ POLY_REFLECTED, si no reg >> 1. */
            reg = (reg >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(reg & 1u)));
        }
    }
    return reg;
}

/* Valor final tal como viaja en el campo CRC32 de la PDU. */
static uint32_t crc32_ieee(const uint8_t* p, size_t n) {
    return crc32_ieee_update(0xFFFFFFFFu, p, n) ^ 0xFFFFFFFFu;
}
```

Sin ramas (apto para MCU con pipeline y para WCET acotado): el término
`0xEDB88320u & (uint32_t)(-(reg & 1))` es una máscara todo-unos / todo-ceros.

---

## 2. Formato de la PDU y qué cubre el CRC

La cabecera EtherTux son **26 bytes en el cable**, todo **little-endian**:

| Offset | Campo | Bytes | Notas |
| ---: | :--- | :--- | :--- |
| +0 | `Type` | 1 | `0x01`–`0x0C` |
| +1 | `Priority` | 1 | `P0`–`P5` |
| +2 | `Flags` | 1 | FEC / Preemptable / Express / Discovery / FRM |
| +3 | `State` | 1 | estado ET-ESM del emisor |
| +4 | `FlowID` | 1 | |
| +5 | `SeqNum` | 4 | LE |
| +9 | `TxTimestamp` | 8 | ns del reloj monotónico, LE |
| +17 | `ET-WKC` | 2 | LE |
| +19 | `BlockID` | 2 | LE (`(bloque<<8) | índice`) |
| +21 | `FlowCount` | 1 | `>= 1` (`1` = sin agregación) |
| **+22** | **`CRC32`** | **4** | **CRC-32/IEEE, almacenado LE** |

Tamaños útiles: `ET_HEADER_SIZE = 26`, `ET_ETH_HDR_SIZE = 14`,
`ET_MAX_PAYLOAD = 1478`, `ET_P0_MAX_FRAME = 64`, `ET_ETHERTYPE = 0x88B5`.

### 2.1 Rango cubierto por el CRC (regla exacta)

El CRC se calcula sobre la **cabecera con los 4 bytes del campo `CRC32` puestos a
cero**, seguida de la **carga útil**:

```
reg = 0xFFFFFFFF
reg = update(reg, header[0 .. 21])   /* +0 .. +21 */
reg = update(reg, {0,0,0,0}, 4)      /* +22 .. +25, el propio campo, a cero */
reg = update(reg, payload, payload_len)
crc_field = reg ^ 0xFFFFFFFF          /* este es el valor a escribir/leer en +22 */
```

La carga útil empieza en **+26** (justo tras la cabecera) y **no incluye** el FCS
de Ethernet (lo gestiona la MAC; el cable lo añade/elimina la NIC, ver
`docs/no/crc32c_soft.md`).

### 2.2 Generar una trama (MCU → SBC)

```c
/* trama[] apunta al inicio de la CABECERA EtherTux (no incluye cabecera Ethernet). */
void et_mcu_fill_crc(uint8_t* trama, size_t payload_len) {
    uint32_t reg = 0xFFFFFFFFu;
    reg = crc32_ieee_update(reg, trama, 22u);       /* +0..+21 */
    static const uint8_t zeros[4] = {0,0,0,0};
    reg = crc32_ieee_update(reg, zeros, 4u);         /* +22..+25 a cero */
    reg = crc32_ieee_update(reg, trama + 26u, payload_len);
    uint32_t crc = reg ^ 0xFFFFFFFFu;
    trama[22] = (uint8_t)(crc      );
    trama[23] = (uint8_t)(crc >>  8);
    trama[24] = (uint8_t)(crc >> 16);
    trama[25] = (uint8_t)(crc >> 24);                /* little-endian */
}
```

### 2.3 Verificar una trama (SBC → MCU)

```c
/* Devuelve 1 si el CRC es correcto. trama = cabecera EtherTux; n = 26 + payload_len. */
int et_mcu_verify_crc(const uint8_t* trama, size_t n) {
    if (n < 26u) return 0;
    size_t payload_len = n - 26u;
    if (payload_len > 1478u) return 0;               /* rechazo por sobrelongitud */

    uint32_t stored = (uint32_t)trama[22]
                    | ((uint32_t)trama[23] <<  8)
                    | ((uint32_t)trama[24] << 16)
                    | ((uint32_t)trama[25] << 24);

    uint32_t reg = 0xFFFFFFFFu;
    reg = crc32_ieee_update(reg, trama, 22u);         /* +0..+21 */
    static const uint8_t zeros[4] = {0,0,0,0};
    reg = crc32_ieee_update(reg, zeros, 4u);           /* +22..+25 a cero */
    reg = crc32_ieee_update(reg, trama + 26u, payload_len);

    return (reg ^ 0xFFFFFFFFu) == stored;
}
```

> **Importante.** La MCU **no** reordena ni descarta el campo `CRC32` antes de
> verificar: lo trata como **4 bytes a cero** en su posición. Es exactamente lo
> que hace el parser de la SBC (`et_pdu_parse`), de modo que ambos coinciden.

---

## 3. Implementación por tabla (software, obligatoria como respaldo)

La ruta bit-a-bit es correcta pero cara (8 iteraciones/byte). En MCUs sin
periférico CRC, usa una **tabla de 256 entradas** alimentada byte a byte:
**~1 iteración/byte**, coste por byte prácticamente constante.

### 3.1 Generación de la tabla (en el arranque, determinista, una sola vez)

```c
static uint32_t crc32_tab[256];

void crc32_tab_init(void) {
    for (uint32_t i = 0u; i < 256u; i++) {
        uint32_t c = i;
        for (unsigned k = 0u; k < 8u; k++) {
            c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1u)));
        }
        crc32_tab[i] = c;
    }
}

static uint32_t crc32_ieee_update_tab(uint32_t reg, const uint8_t* p, size_t n) {
    for (size_t i = 0u; i < n; i++) {
        reg = crc32_tab[(reg ^ p[i]) & 0xFFu] ^ (reg >> 8);
    }
    return reg;
}
```

`crc32_tab_init()` ocupa 1 KiB (256 × 4 B) en RAM o flash; si prefieres coste 0 en
arranque, emite la tabla como `const uint32_t crc32_tab[256]` en `.rodata`
(generada en tiempo de compilación con el mismo bucle). Es **determinista**: el
resultado no depende de la plataforma.

### 3.2 Incremento del rendimiento (opcional, MCUs potentes)

- **Slice-by-4 / slice-by-8**: 4 u 8 tablas de 256 entradas procesan 4/8 B por
  iteración. Coste en flash: 4–8 KiB. Mismo resultado.
- **Palabra a palabra**: alimenta de 32 en 32 bits con la tabla, reduciendo
  iteraciones; útil en MCUs con bus de 32 bits.

Ninguna de estas variantes cambia el **valor**; sólo el rendimiento.

---

## 4. Aceleración por hardware (periférico CRC)

### 4.1 Estrategia general

Los periféricos CRC de MCU **no son todos iguales** en tres ejes que deciden si
pueden producir el CRC reflejado (zlib) directamente:

1. **Polinomio**: fijo `0x04C11DB7` o **programable** (`POLY`/`GPOLY`).
2. **Sentido de los bits**: MSB-first (no reflejado) o con **inversión de
   entrada/salida** (`REV_IN`, `REV_OUT`, `TOTR`, `WAS`…).
3. **Inicialización y XOR final**: algunos permiten fijar `init` y aplicar un XOR
   final; otros no.

**Regla de oro:** configura el periférico, ejecútalo sobre `"123456789"` y
comprueba que obtienes `0xCBF43926`. **Sólo entonces** úsalo para la PDU. Si no
coincide, ajusta la configuración o cae a la tabla software (§3). Este mismo
principio («verificar antes de activar») es el que usa la HAL de la SBC.

### 4.2 STM32 (periférico `CRC`)

**Familias con polinomio y reflexión configurables** (L4, G0, G4, H7, U5, X7…):
el periférico tiene `CRC->POLY`, `CRC->INIT` y bits en `CRC->CR`
(`REV_IN`, `REV_OUT`, `POLYSIZE`). Configuración para obtener el CRC reflejado:

```
CRC->POLY = 0x04C11DB7;        /* polinomio normal */
CRC->INIT = 0xFFFFFFFF;        /* init = 0xFFFFFFFF */
CRC->CR  |= REV_IN_BYTE;       /* REV_IN = inversión por byte (01) */
CRC->CR  |= REV_OUT;           /* REV_OUT = 1 */
/* alimentar los datos y leer CRC->DR */
crc = CRC->DR ^ 0xFFFFFFFF;    /* xorout */
```

**Familias de polinomio fijo, MSB-first** (F0, F1, F2, F3, F4, F7, L0, L1):
`CRC->DR` arranca en `0xFFFFFFFF`, el polinomio es `0x04C11DB7` **no reflejado**
y **no** hay inversión ni XOR final. Ese periférico **no** produce directamente el
valor zlib. Opciones correctas:

- **Invertir los bits de cada byte** de entrada antes de alimentarlo y **invertir
  los 32 bits del resultado** final, más el XOR `0xFFFFFFFF`. Es la técnica
  habitual; el orden exacto (reversión de byte vs. reversión de palabra) **debe
  confirmarse contra el vector `0xCBF43926`** en tu MCU concreta.
- Si el esfuerzo de reversión hace que el software por tabla sea igual de rápido,
  usa la tabla (§3).

> Consulta siempre el **manual de referencia** (capítulo `CRC`) y las **erratas**
> de tu modelo exacto; la configuración de bits de reflexión cambia entre
> subfamilias.

### 4.3 ESP32 / ESP8266 (ESP-IDF)

El ROM del chip ofrece CRC-32 por hardware accesible por función:

```c
#include "esp_rom_crc.h"

uint32_t crc = esp_rom_crc32_le(0xFFFFFFFFu, data, len);  /* CRC reflejado */
crc ^= 0xFFFFFFFFu;                                        /* xorout → zlib */
/* crc == 0xCBF43926 para "123456789" */
```

`esp_rom_crc32_le()` corresponde al CRC reflejado (alimentación encadenable
pasando el registro previo como primer argumento) y `esp_rom_crc32_be()` al no
reflejado. Existe además un periférico CRC en el dominio `DPORT`/`CRC` para
bloques; úsalo sólo si necesitas throughput muy alto y valida siempre el vector.

### 4.4 MCUs sin periférico CRC (p. ej. nRF52/53, RP2040)

No disponen de módulo CRC dedicado para este polinomio. Usa la **tabla software**
(§3). En Cortex-M de 64–150 MHz, la tabla byte-a-byte es suficiente para el
tráfico de una PDU EtherTux y tiene WCET acotado y determinista.

### 4.5 NXP Kinetis (módulo `CRC`), Renesas RA/RX, GD32, TI MSPM0…

Muchos incorporan un CRC **totalmente configurable** (polinomio, `TOT`/`TOTR`
para transposición de bits, `FXOR` para XOR final, `WAS` para alimentación por
byte/palabra). Con `GPOLY = 0x04C11DB7`, reflexión entrada/salida activada e
`init`/`xorout = 0xFFFFFFFF` producen el valor zlib. Configura y **valida con el
vector** como en §4.1.

### 4.6 ARM Cortex-M con extensión CRC (p. ej. Cortex-M con `crc32`)

Si tu núcleo expone la extensión **CRC** (`crc32b/h/w/x` de ARMv8-A/ARMv8-M), esas
instrucciones **implementan IEEE 802.3** (`crc32*`, no `crc32c*`). Encadenadas
sobre palabras de 32 bits dan un CRC-32/IEEE muy rápido y sin periférico. El
sentido coincide con zlib: inicializa el registro a `0xFFFFFFFF`, alimenta con
`crc32w`/`crc32h`/`crc32b` y aplica el XOR final `0xFFFFFFFF`.

> **Aviso**: en **x86-64** la instrucción `crc32` (SSE4.2) implementa
> **Castagnoli**, no IEEE — de ahí que la SBC use plegado carry-less. En **ARM**
> es al contrario: `crc32*` = IEEE. No confundas las dos.

---

## 5. Manejo de payload no contiguo (scatter-gather / FEC)

Si la carga útil está en varios bloques (p. ej. bloques FEC EtherTux), el CRC es
**lineal**: puedes calcularlo por partes con la misma función encadenable:

```c
uint32_t reg = 0xFFFFFFFFu;
reg = crc32_ieee_update(reg, trama, 22u);
reg = crc32_ieee_update(reg, zeros, 4u);
reg = crc32_ieee_update(reg, bloque0, len0);
reg = crc32_ieee_update(reg, bloque1, len1);
/* ... */
uint32_t crc = reg ^ 0xFFFFFFFFu;
```

No necesitas copiar la carga útil a un búfer contiguo. Si necesitas **combinar**
dos CRC ya calculados por separado (p. ej. para reutilizar el CRC de la cabecera
entre tramas que comparten prefijo), usa la conocida `crc32_combine()`
(por ejemplo, la de `zlib`), que aplica `x^(8·len2) mod P` al primer registro;
valídala también con vectores.

---

## 6. Validación en el firmware (resiliencia)

1. **Autotest en el arranque** (una sola vez): calcula el CRC de `"123456789"` por
   hardware y por software. Si difieren o no dan `0xCBF43926`, **desactiva la ruta
   hardware** y sigue en software. Guarda la decisión (no re-detectes cada trama).
2. **Verificación de cada trama entrante** con §2.3 antes de procesarla. Una trama
   con CRC incorrecto se descarta sin efectos secundarios.
3. **Sin asignación dinámica** en el camino de datos: usa búferes estáticos.
4. **WCET acotado**: la tabla byte-a-byte tiene coste lineal y constante por byte;
   el bucle bit-a-bit es 8× más lento pero igualmente acotado.
5. **No confiar en el hardware a ciegas**: si el silicio tiene una errata de CRC o
   una configuración incorrecta, el autotest lo detecta y degrada con seguridad.

### 6.1 Vectores de prueba recomendados

| Entrada (bytes) | `crc32_ieee()` esperado |
| :--- | :--- |
| `""` | `0x00000000` |
| `"123456789"` | `0xCBF43926` |
| `"The quick brown fox jumps over the lazy dog"` | `0x414FA339` |
| `{0x00}` | `0xD202EF8D` |
| `{0xFF}` | `0xFF000000` |

Además, prueba **paridad** de tu ruta hardware contra la tabla software para 32
longitudes (0…31) y varias semillas, igual que hace el autotest de la SBC.

---

## 7. Checklist de aceptación

- [ ] `crc32_ieee("123456789", 9) == 0xCBF43926` en software.
- [ ] `crc32_ieee("", 0) == 0x00000000`.
- [ ] Ruta hardware (si existe) verificada contra el vector y contra el software.
- [ ] Campo `CRC32` escrito/leído **little-endian** en `+22`.
- [ ] CRC calculado sobre cabecera con `CRC32` a **cero** + carga útil.
- [ ] Verificación de tramas entrantes sin asignación dinámica.
- [ ] Degradación a software si el autotest de hardware falla.
- [ ] Interoperabilidad comprobada contra una SBC con `libtuxwarp`: la MCU acepta
      una trama válida y rechaza una alterada en un bit.

---

## 8. Referencias

- Definición canónica y rendimiento en la SBC: `docs/no/crc32c_soft.md`.
- Fuente de la implementación de plegado (x86): `docs/no/integrity/ultracrc.c`.
- Detección de capacidades/backends: `docs/no/accel/hwdet.c`,
  `docs/no/accel/accel_runtime.c`.
- Parser/constructor de la PDU (rango exacto del CRC):
  `src/protocols/ethertux/et_frame.c`.
- API pública en la HAL: `include/hardware/hwaccel.h` (`crc32*`).
