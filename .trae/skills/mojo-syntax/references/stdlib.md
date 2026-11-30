# Biblioteca estándar de Mojo 1.2 — referencia completa

La biblioteca estándar de Mojo (`std`) proporciona casi todo lo necesario para escribir programas: tipos de datos básicos, colecciones, algoritmos, utilidades de sistema, reflexión en tiempo de compilación y soporte para GPU, entre otros. Se organiza en paquetes que se importan con el prefijo `std.` (por ejemplo, `from std.math import ceildiv`). Algunos tipos y traits fundamentales se importan automáticamente a través del **preludio** y no requieren `import`.

> **Nota para Mojo 1.2**: esta referencia refleja los cambios de la versión 1.2.0. Los aspectos más relevantes son: `std.hashlib` se renombró a `std.hash`; `StringSpan` es ahora inmutable; `Layout` transporta la alineación como parámetro de tipo; `FileDescriptor` pasó a llamarse `RawFileDescriptor`; y las funciones `has_*_gpu_accelerator()` fueron eliminadas en favor de `default_accelerator().is_nvidia_gpu()`.

---

## El preludio: tipos auto-importados

El paquete `prelude` contiene los tipos, traits y operaciones que se importan automáticamente en todo programa Mojo. No necesitan `import`. Incluye:

- **Tipos básicos**: `Int`, `UInt`, `Int8`…`Int64`, `Float16`…`Float64`, `Bool`, `String`, `StringSpan`, `StaticString`, `StringLiteral`, `Codepoint`, `Error`, `DType`.
- **Colecciones**: `List`, `Dict`, `Optional`, `Tuple`, `Array`, `Span`.
- **SIMD**: `SIMD`, `Scalar`.
- **Punteros**: `Pointer`, `OptionalPointer`, `Allocation`.
- **Traits**: `AnyType`, `Deinitable`, `Movable`, `Copyable`, `ImplicitlyCopyable`, `RegisterPassable`, `TrivialRegisterPassable`, `Equatable`, `Hashable`, `Writable`.
- **Funciones y utilidades**: `print`, `range`, `len`, `rebind`, `origin_of`.

`Layout` y `dealloc` **no** están en el preludio; deben importarse desde `std.memory`.

---

## `std.algorithm` — operaciones de datos de alto rendimiento

Proporciona primitivas para vectorización (operaciones SIMD sobre datos contiguos), paralelización (distribución de trabajo entre núcleos) y reducciones (agregación de valores).

**Funciones clave**:

| Función | Descripción |
|---------|-------------|
| `vectorize[simd_width](size, func)` | Aplica `func` a bloques SIMD de `simd_width` sobre `size` elementos. |
| `parallelize[func](num_work_items)` | Distribuye `func` entre los núcleos disponibles. |
| `map_reduce[reduce_add](data, mapper)` | Aplica `mapper` a cada elemento y reduce con `reduce_add`. |
| `reduce[func](data)` | Reduce una secuencia con la función binaria `func`. |
| `sync_parallelize` | Variante de `parallelize` con sincronización explícita. |

```mojo
from std.algorithm import vectorize, parallelize, map_reduce, reduce

# Vectorización: procesa 8 elementos a la vez
vectorize[8](size, lambda (i: Int) { ... })

# Reducción paralela
var total = map_reduce[reduce_add](data, lambda (x: Float32) -> Float32 { x * 2.0 })
```

---

## `std.atomic` — operaciones atómicas

Define operaciones atómicas y órdenes de memoria para concurrencia. Úsalo para sincronización de bajo nivel entre hilos.

---

## `std.base64` — codificación base64/base16

Funciones de codificación y decodificación de datos binarios en base64 y base16.

```mojo
from std.base64 import encode, decode
```

---

## `std.benchmark` — benchmarking

Herramientas para medir el rendimiento del código, con análisis estadístico y generación de informes detallados.

---

## `std.bit` — manipulación de bits

Operaciones de bits: manipulación, conteo, rotación y utilidades de potencias de dos (`log2_floor`, etc.).

---

## `std.builtin` — fundamentos del lenguaje

Contiene los tipos incorporados, traits y operaciones fundamentales que constituyen la base de Mojo: `Int`, `String`, `Bool`, `SIMD`, `DType`, `Error`, `Tuple`, `Array`, `Optional`, `Pointer`, `Len`, `Writable`, `Copyable`, `Movable`, `Equatable`, `Hashable`, `rebind`, etc..

---

## `std.collections` — estructuras de datos

El paquete `collections` proporciona las estructuras de datos fundamentales para organizar y gestionar información en programas Mojo.

### Tipos principales

| Tipo | Descripción |
|------|-------------|
| `List[T]` | Array dinámico redimensionable. `append` es O(1) amortizado; acceso por índice O(1). |
| `Dict[K, V]` | Mapa clave-valor. **No es implícitamente copiable**; requiere `.copy()` o transferencia con `^`. |
| `Set[T]` | Conjunto de elementos únicos. |
| `Optional[T]` | Valor que puede estar presente o ausente. |
| `String` | Cadena Unicode con soporte completo (SSO, COW). |
| `StringSpan` | Vista **inmutable** sobre una cadena (v1.2.0). |
| `Array[T, N]` | Array de tamaño fijo verificado en compilación. |
| `Span[T]` | Vista contigua no propietaria sobre memoria. |
| `Deque[T]` | Cola de doble extremo. |
| `LinkedList[T]` | Lista doblemente enlazada. |
| `BinaryHeap[T]` | Montículo binario. |
| `Bitset` | Conjunto compacto de enteros no negativos. |
| `Counter[K]` | Contador de frecuencias. |
| `Interval` | Árbol de intervalos auto-balanceado. |
| `TypeDict` | Mapa de un tipo a uno de un conjunto de tipos. |

### Ejemplos

```mojo
from std.collections import List, Dict, Optional, Set

# List
var lst: List[Int] = [1, 2, 3]
lst.append(4)
var first = lst[0]

# Dict
var d = {"a": 1, "b": 2}
d["c"] = 3
for entry in d.items():
    print(entry.key, entry.value)   # acceso directo, NO entry[].key

# Set
var s = Set[Int]()
s.insert(42)

# Optional
var maybe: Optional[Int] = None
if case .Some(v) = maybe:
    print(v)
```

**Nota sobre literales**: un literal desnudo `[1, 2, 3]` construye un `Array` de tamaño fijo, no un `List`. Para obtener un `List`, anota el tipo explícitamente.

---

## `std.complex` — números complejos

Tipos SIMD y escalares para números complejos, junto con operaciones aritméticas.

---

## `std.compile` — compilación e introspección en runtime

Compilación de funciones en tiempo de ejecución e introspección: ensamblador, IR, linkage y metadatos.

---

## `std.documentation` — generación de documentación

Decoradores y utilidades para la generación automática de documentación a partir de docstrings.

---

## `std.ffi` — interfaz de funciones foráneas (C)

Interfaz para llamar a código C y cargar bibliotecas externas.

---

## `std.format` — formato y escritura

Define los traits `Writable` y `Writer`, que permiten convertir tipos a texto UTF-8 de forma eficiente y sin asignaciones.

**`Writable`**: `write_to(self, mut writer: Some[Writer])`. Si todos los campos de un struct son `Writable`, la implementación se sintetiza por reflexión. Convierte con `String(value)`.

**`Writer`**: interfaz que acepta salida formateada de tipos `Writable`.

```mojo
from std.format import Writable, Writer

@fieldwise_init
struct Point(Writable):
    var x: Float64
    var y: Float64

    def write_to(self, mut writer: Some[Writer]):
        writer.write("Point(", self.x, ", ", self.y, ")")
```

---

## `std.hash` — hashing

**En 1.2, `std.hashlib` se renombró a `std.hash`**. Proporciona el trait `Hashable` y la infraestructura de hashing a través de `Hasher`.

| Función / Trait | Descripción |
|-----------------|-------------|
| `hash(value)` | Hash de un valor `Hashable` usando su implementación subyacente. |
| `hash_bytes(bytes: ImmSpan[Byte]) -> UInt64` | Hash de una secuencia plana de bytes. |
| `Hasher` | Trait para algoritmos de hash incrementales. |
| `default_hasher` | Hasher por defecto. |

```mojo
from std.hash import hash_bytes, default_hasher

var digest = hash_bytes(text.as_bytes())
```

---

## `std.io` — entrada/salida

Operaciones de consola, manejo de archivos y traits de escritura.

**`RawFileDescriptor`** (antes `FileDescriptor` en versiones anteriores): descriptor de archivo de bajo nivel. Implementa `Writer`, por lo que puede usarse con `print(..., file=fd)`.

```mojo
var f = open("my_file.txt", "r")
print(f.read())
f.close()

# Usar RawFileDescriptor como Writer
var fd = RawFileDescriptor(f)
print("hello", file=fd)
```

---

## `std.iter` — iteración

Define el protocolo de iteración central de Mojo a través de los traits `Iterable`, `IterableOwned` e `Iterator`.

| Utilidad | Descripción |
|----------|-------------|
| `Iterable` | Trait para tipos que pueden producir un iterador. |
| `Iterator` | Trait para iteradores (`__next__` lanza `StopIteration`). |
| `enumerate(iterable)` | Itera con índices. |
| `zip(iterables...)` | Itera sobre múltiples iterables en paralelo. |
| `map(func, iterable)` | Aplica `func` a cada elemento. |

```mojo
from std.iter import enumerate, zip, map

for i, x in enumerate(items):
    ...

for a, b in zip(xs, ys):
    ...
```

---

## `std.itertools` — herramientas de iteradores

Herramientas para generación perezosa y transformación de secuencias. Incluye `product()` para productos cartesianos.

---

## `std.logger` — logging

Registro de mensajes con niveles de severidad configurables.

---

## `std.math` — funciones y constantes matemáticas

Funciones matemáticas y constantes para computación numérica: trigonometría, exponenciales, logaritmos, funciones especiales, redondeo, clamping y comportamiento IEEE 754.

### Traits

`Absable`, `Ceilable`, `CeilDivable`, `DivModable`, `Floorable`, `Powable`, `Roundable`, `Truncable`.

### Funciones clave

| Categoría | Funciones |
|-----------|-----------|
| **Trigonométricas** | `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sinh`, `cosh`, `tanh`, `asinh`, `acosh`, `atanh` |
| **Exponenciales/Logarítmicas** | `exp`, `exp2`, `expm1`, `log`, `log2`, `log10`, `log1p`, `logb` |
| **Especiales** | `cbrt`, `erf`, `erfc`, `gamma`, `lgamma`, `hypot`, `remainder`, `scalb`, `nextafter`, `ulp`, `mulwide`, `mulhi`, `frexp` |
| **Utilidades** | `ceildiv`, `align_up`, `align_down`, `clamp`, `min`, `max`, `pow`, `sqrt`, `rsqrt`, `abs`, `divmod`, `gcd`, `factorial`, `comb`, `copysign`, `fma`, `iota`, `isclose` |

### Constantes comptime

`pi`, `e`.

```mojo
from std.math import pi, sin, ceildiv, align_up, clamp, divmod

comptime PI = pi
var angle = sin(2.0 * PI)
var tiles = ceildiv(M, BM)
var addr = align_up(ptr, 64)
var q, r = divmod(a, b)
```

**En 1.2, más de 20 funciones de `std.math` ahora funcionan en GPU** (`atan`, `cbrt`, `erfc`, `lgamma`, `log10`, `hypot`, Bessel, etc.).

---

## `std.memory` — gestión de memoria de bajo nivel

Gestión de memoria de bajo nivel: punteros, asignaciones y espacios de direcciones.

### Asignación

`alloc(Layout[T](length=n))` devuelve un `Allocation[T]`, un handle propietario que el compilador obliga a destruir en cada ruta. Se libera con `dealloc(allocation^)`.

**En 1.2, `Layout` transporta la alineación como parámetro de tipo `Alignment`**.

```mojo
from std.memory import Layout, Allocation, alloc, dealloc

# Sin alineación explícita
var allocation = alloc(Layout[Int32](length=4))
var ptr = allocation.unsafe_ptr()
ptr.unsafe_write(Int32(1))
ptr.unsafe_offset(1).unsafe_write(Int32(2))
dealloc(allocation^)

# Con alineación explícita (v1.2)
comptime align = Alignment.of_bytes[16]()
var aligned_alloc = alloc(Layout[Float32, alignment=align](length=8))
dealloc(aligned_alloc^)
```

### Punteros

| Tipo | Descripción |
|------|-------------|
| `Pointer[T, mut, origin]` | Puntero seguro, no anulable. Desreferencia con `p[]`. |
| `OptionalPointer[T, origin]` | Puntero anulable (nicho nulo). |
| `Allocation[T]` | Handle propietario. |
| `ThinAllocation[T]` | Handle propietario sin `Layout` (para contenedores que ya rastrean su capacidad). |
| `ManagedAllocation[T]` | Handle con `Deinitable` (liberación automática). |

---

## `std.net` — redes

Soporte de red.

---

## `std.origin` — tipos de origen

Define los tipos de origen de Mojo (`Origin`, `MutOrigin`, `ImmOrigin`, `MutAnyOrigin`, `ImmutAnyOrigin`, `MutUntrackedOrigin`, `ImmUntrackedOrigin`, `ImmStaticOrigin`, `origin_of`). Mojo rastrea la procedencia de referencias con **orígenes**, no con "lifetimes".

---

## `std.os` — interfaz con el sistema operativo

Capa de interfaz con el SO: entorno, sistema de archivos y control de procesos.

---

## `std.pathlib` — manipulación de rutas

Manipulación y navegación de rutas del sistema de archivos.

---

## `std.pwd` — base de datos de contraseñas

Búsquedas en la base de datos de contraseñas para información de cuentas de usuario.

---

## `std.python` — interoperabilidad con Python

Importación de paquetes y módulos de Python, llamada a funciones y conversión de tipos (`PythonObject`).

---

## `std.random` — números aleatorios

Generación de números pseudoaleatorios con distribuciones uniforme y normal.

---

## `std.reflection` — reflexión en tiempo de compilación

Reflexión en tiempo de compilación para introspeccionar tipos y funciones de Mojo.

- `reflect[T]` es un alias `comptime` de `Reflected[T]`, un handle con métodos estáticos para consultar el tipo.
- `type_of(x)` devuelve el tipo de una expresión.

```mojo
comptime name = reflect[T].name()
comptime t = type_of(x)

comptime if reflect[T].is_struct():
    ...
```

---

## `std.runtime` — servicios de runtime

Servicios de inicialización en runtime y consultas de hilos de trabajo.

---

## `std.stat` — información de archivos

Constantes de tipo de archivo y detección mediante llamadas al sistema `stat`.

---

## `std.subprocess` — ejecución de procesos

Ejecución de procesos y comandos externos.

---

## `std.sys` — sistema en runtime

I/O, información de hardware, intrínsecos y utilidades de compilación.

**En 1.2 se eliminaron `has_nvidia_gpu_accelerator()`, `has_amd_gpu_accelerator()` y `has_apple_gpu_accelerator()`**. Usa `default_accelerator().is_nvidia_gpu()` o el método correspondiente en `CompilationTarget`.

---

## `std.tempfile` — archivos temporales

Creación, localización y limpieza de archivos y directorios temporales.

---

## `std.testing` — pruebas unitarias

Framework de testing con aserciones y `TestSuite` para descubrimiento y ejecución automática de tests.

### Aserciones

`assert_equal`, `assert_true`, `assert_false`, `assert_raises`, `assert_almost_equal`.

### `TestSuite`

- `discover_tests[__functions_in_module()]()`: descubre y registra todas las funciones `test_*` del módulo.
- `run()`: ejecuta los tests registrados.
- `test[func]()`: registro manual de un test.
- `skip[func]()`: omite un test.

```mojo
from std.testing import assert_equal, assert_raises, TestSuite

def test_my_feature() raises:
    assert_equal(compute(2), 4)
    with assert_raises():
        dangerous_operation()

def main() raises:
    TestSuite.discover_tests[__functions_in_module()]().run()
```

---

## `std.time` — operaciones de tiempo

Relojes monotónicos, contadores de rendimiento, `sleep` y `time_function`.

---

## `std.traits` — traits fundamentales

Traits de ciclo de vida y semántica de valores: `AnyType`, `Deinitable`, `Movable`, `Copyable`, `ImplicitlyCopyable`, `RegisterPassable`, `TrivialRegisterPassable`; y otros como `Equatable`, `Hashable`, `Writable`, `Defaultable`, `Sized`, `Iterable`, `Iterator`.

---

## `std.utils` — utilidades generales

Utilidades generales: indexación, `Variant`, tuplas estáticas y sincronización de hilos.

### `Variant[*Ts]`

Unión discriminada en runtime. En 1.2, las operaciones requieren que la variable sea `mut`, incluso para lectura.

```mojo
from std.utils import Variant

comptime Result = Variant[String, Error]
var r = Result(String("ok"))
if r.isa[String]():
    print(r[String])
```

---

## `std.simd` — primitivas SIMD

Implementa `SIMD[T, n]`, `Scalar[T]`, `DType` y operaciones lane a lane, reducciones y conversiones.

`SIMD` mapea directamente a registros vectoriales de hardware y el compilador genera código óptimo (AVX, NEON, etc.) sin intrínsecos manuales.

### Construcción y operaciones

```mojo
# Broadcast
var v = SIMD[.float32, 4](1.0, 2.0, 3.0, 4.0)
var b = SIMD[.float32, 4](2.0)       # todos los lanes a 2.0

# Aritmética lane a lane
var c = v * b + 1.0

# Comparación y selección
var mask = v.gt(0.0)                 # SIMD[.bool, 4]
var result = mask.select(v * 2, v * -1)

# Reducciones horizontales
var total = v.reduce_add()
var maximum = v.reduce_max()

# Conversión de tipo
var ints = v.cast[.int32]()
```

**En 1.2**: `from_bytes()` / `as_bytes()` usan `Endian.big` / `Endian.little` en lugar de `big_endian: Bool`; se añadieron `to_endian()` / `from_endian()`.

---

## Otros paquetes y módulos

- `std.anytype`
- `std.arc` — punteros con conteo de referencias.
- `std.arg` — argumentos del sistema.
- `std.buffer`
- `std.comparable`
- `std.constrained`
- `std.coroutine`
- `std.counter`
- `std.debug`
- `std.debug_assert`
- `std.dtype`
- `std.env`
- `std.equality_comparable`
- `std.error`
- `std.file`
- `std.file_descriptor`
- `std.float_literal`
- `std.format_int`
- `std.fstat`
- `std.functional`
- `std.identifiable`
- `std.index`
- `std.info`
- `std.inline_array`
- `std.inline_list`
- `std.inline_string`
- `std.int`
- `std.int_literal`
- `std.intrinsics`
- `std.len`
- `std.lock`
- `std.loop`
- `std.polynomial`

---

## Resumen de cambios en la biblioteca estándar (v1.2.0)

| Cambio | Detalle |
|--------|---------|
| `std.hashlib` → `std.hash` | Nueva ruta de importación; `hash_bytes()` para bytes. |
| `StringSpan` inmutable | `MutStringSpan` y `MutStringSlice` eliminados; `StringSpan` ya no tiene parámetro `mut`. |
| `Layout` con alineación | La alineación es un parámetro de tipo `Alignment`; `Allocation` la transporta. |
| `FileDescriptor` → `RawFileDescriptor` | El descriptor es `c_int` y `-1` es el nicho. |
| `has_*_gpu_accelerator()` eliminados | Usar `default_accelerator().is_nvidia_gpu()` en su lugar. |
| Math en GPU | Más de 20 funciones de `std.math` ahora corren en GPU. |
| Closures unificados | `SIMD.reduce(add)` en lugar de `SIMD.reduce[add]()`. |
| Endianness explícito | `Endian.big` / `Endian.little` en lugar de `big_endian: Bool`. |
