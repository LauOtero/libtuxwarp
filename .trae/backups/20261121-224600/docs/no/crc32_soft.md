# CRC en libtuxwarp: CRC-32/IEEE 802.3 (PDU) y FCS de Ethernet

Documento de referencia del cálculo de integridad en `libtuxwarp`. Cubre la
implementación real del HAL (`src/hwaccel/hwaccel.c`), su rendimiento medido y la
relación —y la diferencia— entre el **CRC-32/IEEE 802.3 de la PDU EtherTux** y el
**FCS de la trama Ethernet**, que calcula la tarjeta de red.

> **Cambio de polinomio.** El CRC de la PDU EtherTux es ahora **CRC-32/IEEE 802.3**
> (`0x04C11DB7` / reflejado `0xEDB88320`), el «CRC-32 genérico» que aceleran por
> hardware la inmensa mayoría de MCUs (STM32, ESP32, nRF, RP2040, GD32, Kinetis,
> …) y las CPU de la SBC/mini-PC. La razón es de extremo a extremo: permite que el
> **nodo MCU valide y genere el CRC de la PDU con su periférico CRC por hardware**,
> con coste prácticamente nulo, en lugar de gastar ciclos en software.
>
> El **CRC-32C/Castagnoli** (`0x1EDC6F41`) **sigue presente en la API** de la
> librería como soporte heredado (`crc32c*`), pero **ya no es el CRC de la PDU**.
> El protocolo está en desarrollo: no se mantiene compatibilidad con el CRC-32C
> anterior. Para el firmware de las MCUs, ver el documento dedicado
> `docs/crc32_mcu_firmware.md`.

---

## 1. Resumen ejecutivo

En libtuxwarp conviven **dos sumas de verificación distintas**, en dos capas
distintas, y no deben confundirse:

| Capa | Suma | Polinomio | Quién la calcula | Dónde viaja |
| :--- | :--- | :--- | :--- | :--- |
| Enlace (L2) | **FCS** (Frame Check Sequence) | CRC-32 IEEE 802.3 (`0x04C11DB7`) | **La NIC**, por hardware | Últimos 4 B de la trama en el cable |
| Protocolo (PDU EtherTux) | **CRC-32/IEEE 802.3** | CRC-32 IEEE (`0x04C11DB7` / refl. `0xEDB88320`) | **El software** (`crc32*`) | Campo `CRC32` (+22) de la cabecera EtherTux |

Curiosamente, ambos usan **el mismo polinomio**; lo que cambia es **dónde y quién**
lo calcula. El software **nunca** calcula el FCS: lo añade la tarjeta de red al
transmitir y lo valida y elimina al recibir. El CRC-32 de la PDU **sí** es
responsabilidad del software (en la SBC/PC) o del **periférico CRC por hardware**
(en las MCUs), y es lo que este documento detalla y optimiza.

Ventaja práctica del cambio a IEEE: la mayoría de MCUs incorpora un **periférico
CRC** que implementa exactamente este polinomio; un MCU puede validar la PDU sin
gastar CPU. Ver `docs/crc32_mcu_firmware.md`.

---

## 2. El CRC-32 y el FCS: ¿lo calcula la NIC?

**Sí.** La afirmación «la tarjeta de red calcula el CRC32 y lo incluye
automáticamente en la trama a enviar» es **correcta** para el FCS de Ethernet, y
el proyecto ya está construido de acuerdo con ello.

Cómo funciona, con la ruta real de libtuxwarp:

1. **Transmisión (`et_master.c`).** El software compone la trama empezando en el
   encabezado Ethernet: 6 B destino + 6 B origen + 2 B EtherType
   (`ET_ETH_HDR_SIZE = 14`) y a continuación la PDU EtherTux. La longitud enviada
   es `total = 14 + body`:

   ```c
   memcpy(frame + 6, master->port.mac, 6);
   uint16_t eth_type = htons((uint16_t)ET_ETHERTYPE);
   memcpy(frame + 12, &eth_type, sizeof(eth_type));
   uint32_t body = et_pdu_build(frame + ET_ETH_HDR_SIZE, ..., h, payload, len);
   uint32_t total = ET_ETH_HDR_SIZE + body;
   ```

   **No se escriben 4 bytes de FCS.** La MAC (hardware) los calcula sobre
   DA+SA+EtherType+carga y los **añade** al final del flujo en el cable. Si el
   software añadiera su propio FCS, la trama llegaría con 4 B de más y la NIC
   calcularía el FCS sobre un contenido incorrecto → la trama sería descartada en
   el receptor.

2. **Recepción.** La NIC valida el FCS y, por defecto, lo **elimina** antes de
   entregar la trama al stack. Por eso el parser arranca directamente en
   `ET_ETH_HDR_SIZE`, sin descontar ningún FCS:

   ```c
   uint32_t used = et_pdu_parse(master->rx_frame + ET_ETH_HDR_SIZE, n, ...);
   ```

3. **Contabilidad del cable.** `ET_WIRE_FIXED = 64u` modela el coste real por
   trama: `14 (Ethernet) + 26 (EtherTux) + 4 (FCS) + 20 (preámbulo 7 + SFD 1 +
   IFG 12)`. Los 4 B del FCS figuran aquí como **sobrecarga de cable** (los pone
   la NIC), no como bytes que el software escriba.

> **Conclusión.** El FCS está correctamente delegado en el hardware: el software
> no lo computa ni lo espera. El CRC-32 de la PDU es independiente y sigue siendo
> necesario porque protege la PDU de extremo a extremo, sobrevive a reensamblados,
> agregación de flujos y saltos que pueden recalcular el FCS, y es el único
> extremo-a-extremo verificable por los nodos EtherTux.

> **Nota de portabilidad.** Un contador software del FCS sólo tendría sentido si
> el datapath fuese *zero-copy* sin MAC (p. ej. ciertos modos DPDK/UIO con
> offload desactivado). libtuxwarp usa `AF_PACKET`/`AF_XDP`, donde el FCS siempre
> lo gestiona la NIC; no se implementa ninguna ruta alternativa.

---

## 3. CRC-32/IEEE en el proyecto: diseño

El HAL de `src/hwaccel/hwaccel.c` ofrece **un único punto de entrada**,
`crc32_raw(seed, data, len)`, con **semántica de registro** (sin inversión
inicial ni final). El CRC «estándar» de la PDU se obtiene con
`crc32() = ~crc32_raw(0xFFFFFFFF, data, len)`.

### 3.1 Convención (CRC-32/IEEE 802.3, alias «CRC-32/ISO-HDLC», «zlib»)

| Parámetro | Valor |
| :--- | :--- |
| Polinomio | `0x04C11DB7` (normal), reflejado `0xEDB88320` |
| `init` | `0xFFFFFFFF` |
| `xorout` | `0xFFFFFFFF` |
| `refin` / `refout` | `true` / `true` |
| Vector canónico | `crc32("123456789", 9) == 0xCBF43926` |

El registro se procesa siempre de **byte menos significativo primero** (LFSR
reflejado); por eso la implementación trabaja con `0xEDB88320` y no necesita
invertir los bytes de entrada. `*_raw(seed, data, len)` usa y devuelve el
**registro** sin aplicar `init`/`xorout`; es la forma encadenable apta para
*copy-free*/scatter-gather.

Diseño de ejecución (contratos exigidos al camino caliente):

- **Cero asignaciones, cero locks, cero syscalls, cero recursión.** El despacho
  es **una carga atómica `acquire` + rama predicha + salto indirecto**.
- **Bucles acotados** por `len` o por constantes de compilación → WCET
  demostrable.
- **Tablas en `.rodata`** (generadas en la fase única de init), alineadas a 64 B.
- **Verificación bit-exacta antes de activar**: cada ruta acelerada se compara
  contra la referencia `slice-by-8` en 32 longitudes × 4 semillas **en la CPU
  actual**. Si falla, se descarta permanentemente (*blacklist*). La referencia
  software `slice-by-8` **siempre** está disponible como suelo de degradación.

### 3.2 Tablas y operadores

- `s_c32e_tab[8][256]` — *slice-by-8* (referencia).
- `s_c32e_tab16[16][256]` — *slice-by-16* (16 tablas de 256 entradas, 16 KiB),
  usada también por los plegados para la reducción final.
- La combinación de CRC (`crc16_combine_e`) y las tablas de salto por *nibbles*
  permiten concatenar carriles independientes con coste **constante** (sin
  `idiv`, sin dependencia de la longitud total).

### 3.3 Backends

| Nombre | Plataforma | Técnica |
| :--- | :--- | :--- |
| `slice-by-8` | cualquiera | **Referencia**. 8 tablas, 8 B/iteración. |
| `sw16` | cualquiera | *Slice-by-16*, 16 tablas, 16 B/iteración. |
| `avx2-sw16` | x86-64 | *Slice-by-16* desenrollado a 32 B con `prefetch` (AVX2). |
| `pclmul` | x86-64 | **Plegado carry-less `PCLMULQDQ`**, 4 vías × 128 b (64 B/iteración) + reducción por tabla. Sólo requiere SSE4.1+PCLMULQDQ. |
| `vpclmul` | x86-64 AVX-512 | Plegado `VPCLMULQDQ` sobre 512 b (64 B/iteración). |
| `neon-sw16` | ARM | *Slice-by-16* con carga vectorial de 16 B (NEON). |
| `armv8-crc` | AArch64 | **Instrucción HW IEEE de ARMv8-A**: `crc32x/w/h/b` (¡no `crc32c*`!). 4 carriles + superbloques. |
| `pmull` | AArch64 (crypto) | Plegado `PMULL` de 64 b (bajo `__ARM_FEATURE_CRYPTO`). |

> **Diferencia crítica x86-64 vs AArch64.** En x86-64 la instrucción escalar
> `crc32` (SSE4.2) **sólo implementa Castagnoli (CRC-32C)**, *no* IEEE. Por eso,
> en x86-64 el CRC-32/IEEE no tiene instrucción escalar y la ruta más rápida es
> el **plegado carry-less `pclmul`/`vpclmul`**. En AArch64 ocurre lo contrario:
> `crc32b/h/w/x` **es** IEEE 802.3 y `crc32cb/cw/cx` es Castagnoli.

El backend activo se publica en `hw_caps_t.crc32_backend` y se consulta con
`crc32_active_backend()`. Puede forzarse uno concreto con
`crc32_force_backend("pclmul")` (re-verifica antes de activar; en caso de fallo
degrada a `slice-by-8`).

### 3.4 Selección por medición

Activar «el último que verifica» no refleja el rendimiento real. Por eso, tras
verificar cada ruta disponible, el init **mide** cada backend sobre la MTU de
EtherTux (1504 B, 3 rondas × 256 iteraciones, quedándose con la mejor) y activa
**el más rápido medido**:

```c
#define CRC_SELECT_LEN    1504u
#define CRC_SELECT_ROUNDS 3u
#define CRC_SELECT_ITERS  256u
```

Esto **no altera** el resultado (todas las rutas producen el mismo CRC), ni la
ABI, ni el determinismo: sólo elige la implementación. Es una fase *one-shot* en
la inicialización, nunca en el camino caliente.

### 3.5 Plegado carry-less (backends `pclmul` / `vpclmul` / `pmull`)

El plegado aprovecha la linealidad del CRC sobre GF(2): se procesan 64 B por
iteración como cuatro bloques de 128 b independientes, plegando cada uno con una
multiplicación sin acarreo, y al final se colapsan los cuatro carriles a 128 b y
se reduce con la tabla *slice-by-16*.

Constantes de plegado reflejadas para CRC-32/IEEE (obtenidas de la referencia
`docs/no/integrity/ultracrc.c`, adaptadas al polinomio IEEE):

```c
#define CRC32E_K16_LO 0xAE689191u   /* x^(128+32)   mod P, reflejado bajo/alto */
#define CRC32E_K16_HI 0xCCAA009Eu
#define CRC32E_K64_LO 0x8F352D95u   /* x^(64·8+32)  mod P, reflejado bajo/alto */
#define CRC32E_K64_HI 0x1D9513D7u
```

Bucle principal (WCET acotado; las 4 vías son independientes, lo que oculta la
latencia de `CLMULQDQ` sin dependencia de datos entre iteraciones):

```c
while (len >= 64u) {
    x0 = foldstep(x0, kL, load(p +  0));
    x1 = foldstep(x1, kL, load(p + 16));
    x2 = foldstep(x2, kL, load(p + 32));
    x3 = foldstep(x3, kL, load(p + 48));
    p += 64u; len -= 64u;
}
```

El plegado se **verifica contra la referencia** antes de usarse, de modo que un
posible error de constantes jamás compromete la integridad: el backend se
descarta y se sigue con `sw16`/`slice-by-8`.

### 3.6 Integración en la PDU EtherTux

`et_frame.c` construye y valida la PDU con `crc32_raw` (dos llamadas en
`et_pdu_build_header`, tres en `et_pdu_parse`), `et_aalid.c` deriva el ID local
con `crc32_raw(0xFFFFFFFFu, mac, 6u)`. El campo `CRC32` de la cabecera viaja
**invertido** (`put_le32(out + ET_OFF_CRC, ~c);`) para que el valor en el cable
coincida con el CRC-32/IEEE estándar (`init`/`xorout` = `0xFFFFFFFF`).

### 3.7 CRC-32C (heredado)

Por compatibilidad de API se conserva el motor CRC-32C completo (`crc32c*`, con
sus backends `sse4.2-x4`, `armv8-crc`, `pclmul`, `vpclmulqdq`, …). Ya **no** se
usa en la PDU. Sirve para consumidores externos que aún necesiten Castagnoli y
como control de no-regresión.

---

## 4. Rendimiento medido

Equipo de medida: **AMD Ryzen 7 4800H (Zen 2)**, GCC 16. GB/s sobre búfer caliente
(L1/L2), `bench -m crc`.

### 4.1 CRC-32/IEEE 802.3 (CRC de la PDU)

En x86-64 el backend auto-seleccionado es **`pclmul`** (no hay instrucción escalar
IEEE):

| Tamaño | slice-by-8 | sw16 | avx2-sw16 | **pclmul** |
| ---: | ---: | ---: | ---: | ---: |
| 60 B (trama P0) | 2.00 | 1.46 | 1.47 | **1.91** |
| 552 B | 1.85 | 2.60 | 3.02 | **7.40** |
| 1504 B (MTU) | 1.79 | 2.73 | 3.28 | **10.02** |

(cifras en GB/s; a 1504 B → ~6.66 M tramas/s)

### 4.2 CRC-32C (heredado, referencia comparativa)

| Tamaño | pclmul | **sse4.2-x4** | avx2-sw16 |
| ---: | ---: | ---: | ---: |
| 60 B | 1.91 | **6.23** | 1.45 |
| 552 B | 7.40 | **12.84** | — |
| 1504 B | 10.01 | **15.78** | — |

(cifras en GB/s)

Observaciones:

- En x86-64 el CRC-32/IEEE **sólo** puede acelerarse con plegado carry-less; la
  instrucción `crc32` no aplica. Aun así `pclmul` supera en >3.5× a la mejor ruta
  software (`avx2-sw16`) a partir de 552 B.
- En **AArch64**, donde `crc32*` sí es IEEE, el backend `armv8-crc` suele ganar y
  el mismo esquema de selección lo activa automáticamente.
- Para tramas pequeñas (60 B) la ventaja es intrínsecamente menor (el coste fijo
  domina); la selección mide a 1504 B, representativa del caso de uso de EtherTux.

---

## 5. Determinismo, WCET y resiliencia

- **Determinismo**: el valor del CRC es **idéntico** en todas las rutas y
  plataformas (mismo polinomio, misma convención de registro). El despacho no
  cambia el resultado. No hay ramas dependientes de datos en los bucles
  principales; los restos se tratan con un número fijo de operaciones por byte.
- **WCET**: los bucles están acotados por `len` (superbloques de tamaño constante,
  resto byte-a-byte o por bloques fijos). El coste por byte es prácticamente
  constante salvo en las transiciones de nivel de superbloque, acotadas por
  tramas de tamaño fijo.
- **Resiliencia**: verificación bit-exacta en arranque (32 longitudes × 4
  semillas), *blacklist* permanente de rutas defectuosas, degradación garantizada
  a `slice-by-8`, y `crc32_selftest()` re-verificable en caliente.
- **Sin asignación dinámica** en ningún punto (`crc32*` no reserva memoria).
- **Sin código no verificado en ejecución**: `vpclmul`, `pclmul`, `pmull` y
  `armv8-crc` sólo se activan si están compilados *y* pasan la verificación.

---

## 6. Vectores de referencia

### CRC-32/IEEE 802.3 (PDU)

| Entrada | `crc32()` esperado |
| :--- | :--- |
| `""` (vacío) | `0x00000000` |
| `"123456789"` | `0xCBF43926` |
| `"The quick brown fox jumps over the lazy dog"` | `0x414FA339` |

### CRC-32C (heredado)

| Entrada | `crc32c()` esperado |
| :--- | :--- |
| `""` (vacío) | `0x00000000` |
| `"123456789"` | `0xE3069283` |

Contrato de paridad (probado en `tests/test_hwaccel.c`): para todas las
longitudes, `crc32(buf, len) == crc32_sw(buf, len)` y
`crc32c(buf, len) == crc32c_sw(buf, len)`, y el backend activo se compara contra
la referencia en cada verificación. Además se comprueba que **IEEE y C dan
valores distintos** sobre la misma entrada (polinomios distintos).

---

## 7. Notas de portabilidad

- **x86-64**: `PCLMULQDQ` cubre prácticamente todo el parque desde 2010;
  `vpclmul` requiere AVX-512.
- **AArch64**: `crc32*` (IEEE) es parte de ARMv8-A (obligatoria en ARMv8.1+),
  detección por `HWCAP_CRC32` + verificación; `pmull` requiere la extensión crypto.
- **ARMv7**: sin instrucción CRC; se usa `neon-sw16`.
- **Otras LE**: `slice-by-16`/`slice-by-8`.
- Todas las rutas aceleradas usan atributos `target(...)` a nivel de función, de
  forma que el binario nunca ejecuta instrucciones no soportadas (jamás un
  `SIGILL`).

---

## 8. Resumen de cambios

1. **CRC de la PDU → CRC-32/IEEE 802.3** (`0xEDB88320`): el polinomio genérico
   que aceleran por hardware la casi totalidad de MCUs. Sustituye al CRC-32C en
   `et_frame.c`/`et_aalid.c` (el protocolo es nuevo; sin compatibilidad previa).
2. **Nuevo motor CRC-32/IEEE** en `hwaccel.c`, con backends `slice-by-8`, `sw16`,
   `avx2-sw16`, `pclmul`, `vpclmul`, `neon-sw16`, `armv8-crc` (`crc32b/h/w/x`) y
   `pmull`; mismo esquema de verificación + selección por medición que el motor
   heredado.
3. **API pública nueva**: `crc32`, `crc32_raw`, `crc32_sw`, `crc32_sw_raw`,
   `crc32_sw16_raw`, `crc32_sw16_avx2`, `crc32_sw16_neon`,
   `crc32_active_backend`, `crc32_selftest`, `crc32_force_backend`; capacidad
   publicada en `hw_caps_t.crc32_hw` / `crc32_backend`.
4. **CRC-32C conservado** como soporte heredado (`crc32c*`).
5. **Documento dedicado de firmware MCU** (`docs/crc32_mcu_firmware.md`): cómo usar el
   periférico CRC de cada familia para validar/generar el CRC de la PDU.
