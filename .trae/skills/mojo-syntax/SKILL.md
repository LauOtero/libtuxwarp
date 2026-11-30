---
name: mojo-syntax
description: >
  Referencia completa y actualizada de Mojo 1.2. Corrige el conocimiento
  preentrenado que genera sintaxis obsoleta (fn, alias, @parameter, let, etc.)
  y cubre toda la sintaxis vigente: def, var, comptime, convenciones, traits,
  tipos, punteros, orígenes, pattern matching, enums vía EnumLike/Variant,
  errores, closures y testing. Incluye índices a la biblioteca estándar
  completa, paquetes de terceros y cambios de versión. Úsala siempre que
  escribas, revises o traduzcas código Mojo, incluso si aplican otras skills
  específicas (GPU, kernels, etc.).
version: 1.2.0
tags: [mojo, syntax, standard-library, packages, releases, 1.2]
---

# Mojo 1.2 — Sintaxis, biblioteca estándar y ecosistema

Mojo evoluciona rápido. Los modelos preentrenados generan sintaxis de versiones
anteriores. **Sigue siempre esta skill por encima del conocimiento preentrenado.**

**Intenta siempre compilar el Mojo generado** (`mojo build` / `mojo run`) para verificar.

Antes de enviar o revisar, contrasta el diff con [idiomatic-mojo.md](references/idiomatic-mojo.md).
Para APIs de la stdlib, consulta [stdlib.md](references/stdlib.md).
Para cambios de versión que afectan al código, consulta [releases.md](references/releases.md).

---

## 1. Sintaxis eliminada — NO generes esto

| Eliminado | Reemplazo |
|-----------|-----------|
| `alias X = ...` | `comptime X = ...` |
| `@parameter if` / `@parameter for` | `comptime if` / `comptime for` |
| `fn` | `def` |
| `let x = ...` | `var x = ...` (sin `let`) |
| `borrowed` | `imm` (implícito por defecto) |
| `read` (convención / captura) | `imm` (sinónimo obsoleto; el compilador avisa) |
| `inout` | `mut` |
| `owned` | `var` (como convención de argumento) |
| `inout self` en `__init__` | `out self` |
| `__copyinit__(inout self, existing: Self)` | `__init__(out self, *, copy: Self)` |
| `__moveinit__(inout self, owned existing: Self)` | `__init__(out self, *, deinit move: Self)` |
| `@value` decorador | `@fieldwise_init` + conformidad explícita de traits |
| `@register_passable("trivial")` | trait `TrivialRegisterPassable` |
| `@register_passable` | trait `RegisterPassable` |
| `Stringable` / `__str__` | `Writable` / `write_to` |
| `from collections import ...` | `from std.collections import ...` |
| `from memory import ...` | `from std.memory import ...` |
| `from sys import ...` | `from std.sys import ...` |
| `from os import ...` | `from std.os import ...` |
| `from pathlib import ...` | `from std.pathlib import ...` |
| `from hashlib import ...` | `from std.hash import ...` (v1.2.0) |
| `s[i]` | `s[byte=i]` — devuelve `StringSlice` |
| `s[0:10]`, `s[:5]` | Sin sintaxis de slice; usa `s.codepoint_slices()` |
| `constrained(cond, msg)` | `comptime assert cond, msg` |
| `DynamicVector[T]` | `List[T]` |
| `InlinedFixedVector[T, N]` | `Array[T, N]` |
| `Tensor[T]` | No está en la stdlib |
| `MutUnsafePointer` / `ImmUnsafePointer` | `MutPointer` / `ImmPointer` |
| `OptionalUnsafePointer` | `OptionalPointer` |
| `escaping`, `capturing`, `@__parameter`, `@__copy_capture` | Capturas `{imm}` / `{var x}` / `{mut x}` |
| `__del__(deinit self)` | `__deinit__(deinit self)` |
| `StringSlice` (mutabilidad) | `StringSpan` es **inmutable**; `MutStringSpan` eliminado (v1.2.0) |
| `async` / `await` (sin prefijo) | `__async` / `__await` (siguen inestables) |
| `FileDescriptor` | `RawFileDescriptor` (v1.2.0) |
| `has_nvidia_gpu_accelerator()` / etc. | `default_accelerator().is_nvidia_gpu()` (v1.2.0) |
| `sum()` en `CoordLike` | Eliminado; usa `product()` (v1.2.0) |
| `.__comptime_assert` | `comptime assert` |

---

## 2. Sintaxis vigente esencial

### 2.1 Funciones

`def` es la única palabra clave de función. `fn` fue eliminado y es un error de análisis grave.

```mojo
def add(a: Int, b: Int) -> Int:
    return a + b

def load(path: String) raises -> String:   # raises explícito
    return open(path).read()

def greet(name: String) -> String:
    return t"Hello, {name}!"
```

`def` **no** implica `raises`. Añade `raises` a cualquier función que pueda lanzar.

### 2.2 Variables

`var` es obligatorio para cada nueva declaración. Reasignar no necesita `var`.

```mojo
var count = 0
var name: String = "Mojo"
count = count + 1

# Predeclarar si se asigna en ramas
var x: Int
if cond:
    x = 1
else:
    x = 2
```

### 2.3 `comptime`

Reemplaza `alias`, `@parameter if` y `@parameter for`.

```mojo
comptime N = 1024
comptime MyType = Int
comptime if condition:
    ...
comptime for i in range(10):
    ...
comptime assert N > 0, "N debe ser positivo"   # dentro de una función
```

Dentro de structs, `comptime` define constantes asociadas y alias de tipo.

### 2.4 Convenciones de argumentos

El valor por defecto es `imm` (préstamo inmutable; `read` es un sinónimo obsoleto).

```mojo
def __init__(out self, var value: String):   # out: salida no inicializada; var: propio
def modify(mut self):                         # mut: referencia mutable
def consume(deinit self):                     # deinit: consumidor
def view(ref self) -> ref[self] Self.T:       # ref: referencia con origen
```

- `var` y `ref` son **palabras clave duras**: no pueden usarse como identificadores.
- `imm`, `read`, `mut`, `out`, `deinit` son palabras clave **suaves**: válidas como
  nombres locales, pero **inválidas como nombres de argumentos**.

### 2.5 Tipos y literales

- Todos los numéricos son `SIMD[T, 1]` (`Scalar`).
- Literales polimórficos: `FloatLiteral`, `IntLiteral` se adaptan al contexto.
- Sin conversión numérica implícita entre variables: `Float32(i)`, `Int(x)`,
  `v.cast[.dtype]()`.
- Literal desnudo `[1, 2, 3]` construye un **`Array`** de tamaño fijo, no un `List`.
  Para `List`, anota: `var nums: List[Int] = [1, 2, 3]`.
- `Dict` literal: `{"a": 1, "b": 2}`.
- `String`: `s[byte=i]` para acceso por byte; sin slices; `s.codepoint_slices()`
  para iterar. `len(s)` está obsoleto; usa `s.byte_length()` o `s.count_codepoints()`.
- `StringSpan` es **inmutable** desde 1.2.0; no existe `MutStringSpan`.

### 2.6 Operadores y control de flujo

```mojo
a + b, a - b, a * b, a / b, a // b, a % b, a ** b
a == b, a != b, a < b, a <= b, a > b, a >= b
a and b, a or b, not a
a & b, a | b, a ^ b, ~a, a << n, a >> n

if condition:
    ...
elif other:
    ...
else:
    ...

for item in collection:
    ...
for i in range(10):
    ...
for index, value in enumerate(items):
    ...
for a, b in zip(xs, ys):
    ...

while condition:
    ...
```

### 2.7 Structs y traits

```mojo
@fieldwise_init
struct Point(Copyable, Movable, Writable):
    var x: Float64
    var y: Float64

# Parámetros y Self-calificación
struct Container[T: Writable]:
    var data: Self.T
    def size(self) -> Self.T:
        return self.data
```

Jerarquía de traits: `AnyType` → `Deinitable` → `Movable` → `Copyable` →
`ImplicitlyCopyable`; `RegisterPassable` → `TrivialRegisterPassable`.

### 2.8 Pattern matching (estabilizado en 1.2)

```mojo
match value:
    case 0 | 1 | 2:              # literales + or
    case == expected:            # comparación explícita
    case n if n < 0:             # guard (no cubre)
    case (0, y):                 # tuplas
    case Point(x=x, y=0):        # campos de struct
    case .Some(0):               # EnumLike con payload
    case var y:                  # copia propia
    case 0 as n:                 # enlaza el sujeto
    case _:                      # wildcard

comptime match dtype:
    case .float32 | .float64:
        ...
    case _:
        comptime assert False, t"unsupported {dtype}"

if case .Some(w) = opt:
    ...
while case .Some(item) = get_next():
    ...
var rank = my_rank.or_else(Int(ctx.id()))
```

**Regla de `==` en patrones:** una ruta con puntos o un caso de enum compara;
un nombre desnudo enlaza; todo lo demás necesita `==`.

List destructuring: `var [first, *middle, last] = values`.

### 2.9 Enums en 1.2 (carencia y soluciones)

Mojo 1.2 **no tiene `enum` nativo**. Hay una propuesta abierta
(`proposals/enums.md`) para la sintaxis `enum Color: case red`, pero no está
implementada. Usa estos mecanismos oficiales:

**`EnumLike`**: trait para structs con alternativas nombradas y mutuamente
excluyentes. Permite `case .NAME` y diagnósticos de exhaustividad.

```mojo
@fieldwise_init
struct Color(EnumLike, TrivialRegisterPassable):
    var value: Int32
    comptime Red = Self(0)
    comptime Green = Self(1)
    comptime Blue = Self(2)
    comptime _enum_case_names = ParameterList.of[
        "Red".value, "Green".value, "Blue".value
    ].values
    comptime _enum_case_types = TypeList.splat[3, NoneType].values
    def _get_enum_discriminant(self) -> Int:
        return Int(self.value)
    def _unsafe_get_enum_payload[id: Int](ref self) -> ...:
        comptime assert False, "Color no tiene payload"

def describe(c: Color) -> String:
    match c:
        case .Red:   return "rojo"
        case .Green: return "verde"
        case .Blue:  return "azul"
```

Para enums **abiertos** (códigos de error del SO, flags), añade
`comptime _enum_is_exhaustive = False` y un `case _` en cada `match`.

**`Variant[*Ts]`**: unión discriminada en runtime para valores de varios tipos.
Requiere import: `from std.utils import Variant`.

```mojo
comptime Result = Variant[String, Error]
var r = Result(String("ok"))
if r.isa[String]():
    print(r[String])
```

**Limitaciones de 1.2:** las operaciones sobre `Variant` requieren que la
variable sea `mut`, incluso para lectura.

**`comptime`**: constantes simples para enums estilo C.

### 2.10 Punteros, memoria y orígenes

| Tipo | Uso |
|------|-----|
| `Pointer[T, mut, origin]` | Seguro, no anulable. Desreferencia con `p[]`. |
| `OptionalPointer[T, origin]` | Puntero anulable (nicho nulo). |
| `Allocation[T]` | Handle propietario devuelto por `alloc`. |
| `Span(list)` | Vista contigua no propietaria. |

```mojo
from std.memory import Layout, Allocation, alloc, dealloc

var allocation = alloc(Layout[Int32](length=4))
var ptr = allocation.unsafe_ptr()
ptr.unsafe_write(Int32(1))
ptr.unsafe_offset(1).unsafe_write(Int32(2))
dealloc(allocation^)
```

Obsoletos: `p[i]` → `p[unsafe_offset=i]`, `p + i` → `p.unsafe_offset(i)`,
`p.load()` → `p.unsafe_load()`, `alloc[T](n)` → `alloc(Layout[T](length=n))`.

Mojo rastrea la procedencia de referencias con **orígenes**, no con "lifetimes".

### 2.11 Errores

```mojo
def might_fail() raises -> Int:
    raise Error("algo salió mal")

def parse(s: String) raises Int -> Int:
    raise 42

try:
    var x = parse("bad")
except err:
    print("código:", err)
```

**Async sigue inestable**: escribe `__async def` y `__await`; los tipos son
privados. No escribas Mojo async todavía.

### 2.12 Closures

```mojo
comptime MyFn = def(Int) -> None
def runner[F: def(Int) -> None](f: F): ...

def closure(i: Int) {mut count, imm ptr, var x}:
    count += ptr[i] + x^
```

`lambda` existe para expresiones de una línea, **con tipos obligatorios**:
`var f = lambda (x: Int) -> Int: x * 2`.

### 2.13 Testing

```mojo
from std.testing import assert_equal, assert_true, assert_raises, TestSuite

def test_my_feature() raises:
    assert_equal(compute(2), 4)
    with assert_raises():
        dangerous_operation()

def main() raises:
    TestSuite.discover_tests[__functions_in_module()]().run()
```

`mojo test` fue eliminado; ejecuta con `mojo run`.

---

## 3. Biblioteca estándar de Mojo 1.2

Los **tipos del preludio** (`Int`, `String`, `Bool`, `List`, `Dict`, `Optional`,
`SIMD`, `Float32`/`Float64`, `UInt8`, `Pointer`, `Span`, `Error`, `DType`,
`Writable`, `Copyable`, `Movable`, `Equatable`, `Hashable`, `rebind`, `print`,
`range`, `len`) **no necesitan import**. El resto requiere
`from std.<paquete> import ...`.

`Layout` y `dealloc` **no** están en el preludio: `from std.memory import ...`.

### 3.1 `std.algorithm` — operaciones de datos de alto rendimiento

Vectorización, paralelización, reducciones, memoria.

```mojo
from std.algorithm import vectorize, parallelize, map_reduce, reduce

vectorize[simd_width](size, func)
parallelize[func](num_work_items)
var total = map_reduce[reduce_add](data, mapper)
```

### 3.2 `std.atomic` — operaciones atómicas

Órdenes de memoria y operaciones atómicas para concurrencia.

### 3.3 `std.base64` — codificación base64/base16

```mojo
from std.base64 import encode, decode
```

### 3.4 `std.benchmark` — benchmarking

Análisis estadístico y generación de informes de rendimiento.

### 3.5 `std.bit` — manipulación de bits

Conteo, rotación, potencias de dos, `log2_floor`, etc.

### 3.6 `std.builtin` — fundamentos del lenguaje

Tipos incorporados, traits y operaciones fundamentales: `Int`, `String`, `Bool`,
`SIMD`, `DType`, `Error`, `Tuple`, `Array`, `Optional`, `Pointer`, `Len`,
`Writable`, `Copyable`, `Movable`, `Equatable`, `Hashable`, `rebind`, etc.

### 3.7 `std.collections` — estructuras de datos

**`List[T]`**: secuencia dinámica redimensionable.

```mojo
var lst: List[Int] = [1, 2, 3]
lst.append(4)
lst.pop()
var first = lst[0]
```

**`Dict[K, V]`**: mapa clave-valor.

```mojo
var d = {"a": 1, "b": 2}
d["c"] = 3
for entry in d.items():
    print(entry.key, entry.value)   # acceso directo, NO entry[].key
```

**`Set[T]`** (requiere import), **`Optional[T]`**, **`String`**, **`StringSpan`**,
**`Array[T, N]`**, **`InlineArray`**, **`Span`**, **`Deque`**, **`LinkedList`**,
**`BinaryHeap`**, **`Bitset`**, **`Counter`**, **`Interval`**, **`TypeDict`**.

### 3.8 `std.complex` — números complejos

Tipos SIMD y escalares, operaciones aritméticas.

### 3.9 `std.compile` — compilación e introspección en runtime

Assembler, IR, linkage, metadatos.

### 3.10 `std.documentation` — generación de documentación

Decoradores y utilidades para docstrings.

### 3.11 `std.ffi` — interfaz de funciones foráneas (C)

Llamada a código C y carga de bibliotecas.

### 3.12 `std.format` — formato y escritura

**`Writable`**: `write_to(self, mut writer: Some[Writer])` y `write_repr_to(...)`.
Implementación por defecto vía reflexión si todos los campos son `Writable`.
Convierte con `String(value)`.

```mojo
struct MyType(Writable):
    var x: Int
    def write_to(self, mut writer: Some[Writer]):
        writer.write("MyType(", self.x, ")")
```

### 3.13 `std.hash` — hashing

`Hashable`, `Hasher`, `hash()`, `hash_bytes()`.

**En 1.2, `std.hashlib` se renombró a `std.hash`.** `hash_bytes(text.as_bytes())`
reemplaza al antiguo `hash(ptr, len)`.

### 3.14 `std.io` — entrada/salida

Consola, archivos, `RawFileDescriptor`, `open()`, `read()`, `write()`, `print()`,
`input()`.

```mojo
var f = open("my_file.txt", "r")
print(f.read())
f.close()
```

**En 1.2, `FileDescriptor` se renombró a `RawFileDescriptor`**; el descriptor es
`c_int` y el valor `-1` es el nicho.

### 3.15 `std.iter` — iteración

`Iterable`, `Iterator`, `enumerate`, `zip`, `map`.

```mojo
from std.iter import enumerate, zip, map

for index, value in enumerate(items):
    ...
for a, b in zip(xs, ys):
    ...
```

### 3.16 `std.itertools` — herramientas de iteradores

`product()` (producto cartesiano), generación perezosa, transformación.

### 3.17 `std.logger` — logging

Niveles de severidad configurables.

### 3.18 `std.math` — funciones y constantes matemáticas

**Trigonométricas**: `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sinh`,
`cosh`, `tanh`, `asinh`, `acosh`, `atanh`.

**Exponenciales/logarítmicas**: `exp`, `exp2`, `expm1`, `log`, `log2`, `log10`,
`log1p`, `logb`.

**Especiales**: `cbrt`, `erf`, `erfc`, `gamma`, `lgamma`, `hypot`, `remainder`,
`scalb`, `nextafter`, `ulp`, `mulwide`, `mulhi`, `frexp`.

**Utilidades**: `ceildiv`, `align_up`, `align_down`, `clamp`, `min`, `max`, `pow`,
`sqrt`, `rsqrt`, `abs`.

**Constantes comptime**: `pi`, `e`.

```mojo
from std.math import pi, sin, cos, ceildiv, align_up, clamp

comptime PI = pi
var angle = sin(2.0 * PI)
var tiles = ceildiv(M, BM)
var addr = align_up(ptr, 64)
```

**En 1.2, muchas funciones de `std.math` se implementaron en Mojo puro y ahora
funcionan en GPU** (`atan`, `cbrt`, `erfc`, `lgamma`, `log10`, `remainder`,
`hypot`, funciones de Bessel, etc.).

### 3.19 `std.memory` — gestión de memoria de bajo nivel

`Pointer`, `Allocation`, `Layout`, `alloc`, `dealloc`, `ThinAllocation`,
`ManagedAllocation`, espacios de direcciones.

```mojo
from std.memory import Layout, Allocation, alloc, dealloc
var allocation = alloc(Layout[Float32](length=4))
var ptr = allocation.unsafe_ptr()
dealloc(allocation^)
```

**En 1.2, `Layout` lleva la alineación como parámetro de tipo `Alignment`**;
`Allocation` y `ManagedAllocation` la transportan.

### 3.20 `std.net` — redes

Soporte de red.

### 3.21 `std.origin` — tipos de origen

`Origin`, `MutOrigin`, `ImmOrigin`, `MutAnyOrigin`, `ImmutAnyOrigin`,
`MutUntrackedOrigin`, `ImmUntrackedOrigin`, `ImmStaticOrigin`, `origin_of()`.

### 3.22 `std.os` — interfaz con el sistema operativo

Entorno, sistema de archivos, control de procesos.

### 3.23 `std.pathlib` — manipulación de rutas

Navegación y manipulación del sistema de archivos.

### 3.24 `std.prelude` — preludio

Tipos, traits y operaciones auto-importados.

### 3.25 `std.pwd` — base de datos de contraseñas

Búsquedas de información de cuentas de usuario.

### 3.26 `std.python` — interoperabilidad con Python

Importación de paquetes, llamadas a funciones, conversión de tipos
(`PythonObject`).

### 3.27 `std.random` — números aleatorios

Distribuciones uniforme y normal.

### 3.28 `std.reflection` — reflexión en tiempo de compilación

`reflect[T]`, `type_of(x)`, `ReflectedFn[func]` para introspección de tipos y
funciones.

```mojo
comptime name = reflect[T].name()
comptime t = type_of(x)
```

### 3.29 `std.runtime` — servicios de runtime

Inicialización y consultas de hilos de trabajo.

### 3.30 `std.stat` — información de archivos

Constantes de tipo de archivo y detección mediante `stat`.

### 3.31 `std.subprocess` — ejecución de procesos

Ejecución de comandos externos.

### 3.32 `std.sys` — sistema en runtime

I/O, información de hardware, intrinsics, utilidades de compilación.

**En 1.2 se eliminaron `has_nvidia_gpu_accelerator()`,
`has_amd_gpu_accelerator()`, `has_apple_gpu_accelerator()`.** Usa
`default_accelerator().is_nvidia_gpu()` o el método correspondiente en
`CompilationTarget`.

### 3.33 `std.tempfile` — archivos temporales

Creación, localización y limpieza de archivos y directorios temporales.

### 3.34 `std.testing` — pruebas unitarias

`assert_equal`, `assert_true`, `assert_false`, `assert_raises`,
`assert_almost_equal`, `TestSuite`, `TestResult`.

```mojo
from std.testing import assert_equal, TestSuite

def test_something() raises:
    assert_equal(1 + 1, 2)

def main() raises:
    TestSuite.discover_tests[__functions_in_module()]().run()
```

### 3.35 `std.time` — operaciones de tiempo

Relojes monotónicos, contadores de rendimiento, `sleep`, `time_function`.

### 3.36 `std.traits` — traits fundamentales

Traits de ciclo de vida y semántica de valores: `AnyType`, `Deinitable`,
`Movable`, `Copyable`, `ImplicitlyCopyable`, `RegisterPassable`,
`TrivialRegisterPassable`; y otros como `Equatable`, `Hashable`, `Writable`,
`Defaultable`, `Sized`, `Iterable`, `Iterator`.

### 3.37 `std.utils` — utilidades generales

Indexación, `Variant`, tuplas estáticas, sincronización de hilos, `numerics`
(`nextafter`).

```mojo
from std.utils import Variant

comptime Result = Variant[String, Error]
var r = Result(String("ok"))
if r.isa[String]():
    print(r[String])
```

**En 1.2, las operaciones sobre `Variant` requieren que la variable sea `mut`,
incluso para lectura.**

### 3.38 `std.simd` — primitivas SIMD

`SIMD[T, n]`, `Scalar[T]`, `DType`, `FastMathFlag`, operaciones lane a lane,
reducciones.

```mojo
var v = SIMD[.float32, 4](1.0, 2.0, 3.0, 4.0)
v[0]                               # leer lane
v.cast[.uint32]()                  # cast por lane
v.clamp(0.0, 1.0)
v.reduce_add()                     # reducción horizontal
```

**En 1.2**: `SIMD.from_bytes()` / `as_bytes()` usan `Endian.big` / `Endian.little`
en lugar de `big_endian: Bool`. Nuevos `to_endian()` / `from_endian()`.
`is_big_endian()` / `is_little_endian()` depreciados.

### 3.39 Otros paquetes

`std.anytype`, `std.arc` (punteros con conteo de referencias), `std.arg`
(argumentos del sistema), `std.buffer`, `std.comparable`, `std.constrained`,
`std.coroutine`, `std.counter`, `std.debug`, `std.debug_assert`, `std.dtype`,
`std.env`, `std.equality_comparable`, `std.error`, `std.file`,
`std.file_descriptor`, `std.float_literal`, `std.format_int`, `std.fstat`,
`std.functional`, `std.identifiable`, `std.index`, `std.info`, `std.inline_array`,
`std.inline_list`, `std.inline_string`, `std.int`, `std.int_literal`,
`std.intrinsics`, `std.len`, `std.lock`, `std.loop`, `std.polynomial`.

---

## 4. Paquetes de terceros

Se distribuyen como paquetes conda desde el canal `modular-community`. Se
instalan con `pixi add <paquete>` añadiendo el canal en `pixi.toml`:

```toml
[workspace]
channels = [
  "https://conda.modular.com/max-nightly",
  "https://repo.prefix.dev/modular-community",
  "conda-forge",
]
```

| Paquete | Descripción |
|---------|-------------|
| **NuMojo** | Computación numérica estilo NumPy (actualizado a 1.2.0) |
| **Linamo** | Álgebra lineal (actualizado a 1.2.0) |
| **SciJo** | Computación científica (actualizado a 1.2.0) |
| **argmojo** | Parser de argumentos CLI (actualizado a 1.2.0) |
| **APN Mojo** | Precisión arbitraria |
| **decimo** | Enteros arbitrarios y decimales de 128 bits (actualizado a 1.2.0) |
| **axisweave-mojo** | Operaciones tensoriales con ejes nombrados |
| **Bridge** | Conversión de objetos Python ↔ Mojo |
| **crypto** | Algoritmos criptográficos |
| **cvc5 Mojo** | Bindings para solver SMT cvc5 |
| **duckdb-mojo** | DuckDB para Mojo |
| **EmberJson** | Procesamiento de JSON |
| **mojo-tls** | TLS |
| **mojo-dotenv** | Carga de `.env` |
| **mojo-intel-gpu** | Soporte para GPUs Intel |
| **Mojo_community-lib** | Colección comunitaria de utilidades |
| **mojo-hash** | Funciones hash |
| **mojo-console-style-print** | Salida de terminal con estilo |

**Verifica compatibilidad con Mojo 1.2** antes de usar un paquete (muchos
declaran `mojo-compiler=1.1.0` o `<1.2.0`).

---

## 5. Cambios de versión

### 5.1 Mojo 1.2.0 (octubre 2026)

**Pattern matching estabilizado**:
- `match` / `case` con literales, tuplas, structs, guardas, or-patterns,
  wildcard, bindings `var`/`ref`.
- `comptime match` para sujetos de tiempo de compilación.
- `if case` / `while case` para desenvolver opcionales y despachar por forma.
- List destructuring: `var [first, *middle, last] = values`.
- `where <cond> else "<msg>"` como nueva sintaxis preferida.

**Strings y spans**:
- `StringSpan` es **inmutable**. Se eliminan `MutStringSpan`, `MutStringSlice` y
  el parámetro `mut` de `StringSpan`.
- `String.isspace()` → `is_ascii_whitespace()` (la antigua sigue funcionando pero
  está depreciada).
- `String.startswith()` / `endswith()` ahora son O(afijo), no O(string).

**Hashing**:
- `std.hashlib` → `std.hash`.
- `hash_bytes()` para bytes; `hash()` sigue siendo para `Hashable`.
- `Hasher.finish()` ya no toma su argumento por convención móvil.

**SIMD y endianness**:
- `SIMD.from_bytes()` / `as_bytes()` usan `Endian.big` / `Endian.little` en
  lugar de `big_endian: Bool`.
- `to_endian()` / `from_endian()` nuevos.
- `is_big_endian()` / `is_little_endian()` depreciados.

**Math en GPU**:
- Más de 20 funciones de `std.math` ahora se implementan en Mojo y corren en
  GPU: `atan`, `cbrt`, `erfc`, `lgamma`, `log10`, `remainder`, `hypot`, Bessel,
  etc.
- `mulwide()` y `mulhi()` ya no son solo para GPU.

**Closures unificados**:
- `Tuple.consume_elements()`, `SIMD.reduce()`, etc. toman el handler como
  **closure de runtime**, no como parámetro comptime.
- `v.reduce(add)` en lugar de `v.reduce[add]()`.

**Memoria**:
- `Layout` lleva la alineación como parámetro `Alignment`.
- `Allocation` / `ManagedAllocation` transportan la alineación.
- `ThinAllocation` no la lleva; se pasa a `unsafe_with_layout()`.

**Eliminaciones**:
- `has_nvidia_gpu_accelerator()`, `has_amd_gpu_accelerator()`,
  `has_apple_gpu_accelerator()`.
- `sum()` y `inner_product()` en `CoordLike`.
- `FileDescriptor` → `RawFileDescriptor` (el descriptor es `c_int` y el valor
  `-1` es el nicho).

**Async**:
- `async` / `await` se renombran a `__async` / `__await` para marcar que siguen
  inestables. Los tipos son privados; **no escribas Mojo async todavía**.

### 5.2 Cambios de 1.1 que aún importan

- **Walrus (`:=`)** solo puede asignar a una variable existente;
  `if var id := ...` es inválido. `rebind` no es un cast.
- **`StringSlice` mutable eliminado** (preludio a 1.2).
- **Referencias a miembros contextuales**: `.float32` resuelve contra el tipo
  esperado; `SIMD[.float64, 4]` en lugar de `SIMD[DType.float64, 4]`.

### 5.3 Cambios de 1.0 que aún importan

- **`fn` eliminado**; `def` es la única palabra clave de función.
- **`alias` → `comptime`**.
- **`let` eliminado**; `var` obligatorio.
- **Literales de colección desnudos construyen `Array`, no `List`.**
- **`lambda` con tipos obligatorios** para expresiones de una línea.

---

## 6. Carencias conocidas y cómo suplirlas (1.2)

| Carencia | Estado | Solución actual |
|----------|--------|-----------------|
| `enum` nativo | Propuesta `enums.md` (concept proposal), no implementado | `EnumLike` + `match`/`comptime match`; `Variant` para uniones de tipos; `comptime` para constantes |
| `lambda` sin tipos | No soportado | `lambda (x: T) -> R:` con tipos; o `def` anidado con capturas |
| Async estable | Inacabado, tipos privados | No escribir Mojo async; usa `__async`/`__await` solo si es imprescindible |
| `Variant` con origen | Pendiente | Requiere `mut` incluso para lectura |
| `Tensor[T]` en stdlib | No existe | Usa `SIMD`, `List`, `Pointer`, o TileTensor en kernels |
| `let` | Eliminado | `var` |
| `fn` | Eliminado | `def` |
| `alias` | Reemplazado (sinónimo) | `comptime` |
| `@parameter if/for` | Eliminado | `comptime if` / `comptime for` |
| Slice de `String` | No soportado | `s.codepoint_slices()` o `String` FFI |
| Índices negativos en `List` | Rechazado en compilación | `lst[len(lst) - 1]` |
| `StringSpan` mutable | Eliminado en 1.2.0 | `StringSpan` inmutable |
| `rebind` como cast | No es un cast | Usa `ptr.unsafe_bitcast[T]()` o `x.cast[DType]()` |
| Alineación dinámica en `Layout` | Solo compile-time | `Alignment.of[T]()` o `Alignment.of_bytes[n]()` |

---

## 7. Cheat sheets oficiales

Disponibles en `https://mojolang.org/docs/reference/cheat-sheets/`:

| Cheat sheet | Contenido clave |
|-------------|-----------------|
| **Basics** | `def main()`, `var`/`ref`, tipos numéricos, operadores, `print`. |
| **Types & literals** | Números, SIMD, conversiones explícitas, literales polimórficos. |
| **Conversions** | `Int(x)`, `Float64(i)`, `String(v)`, `.cast[.dtype]()`, `bitcast`. |
| **Expressions** | Identificadores, literales, tuplas, subíndices, slices, ternario, walrus. |
| **Simple statements** | `import`, expresión, asignación (`var`, `ref`, `comptime`), `pass`, `return`. |
| **Compile-time** | `comptime`, parámetros `[]`, `where`, conformidades, `reflect[T]`, `type_of(x)`, `global_constant`. |
| **Traits** | `AnyType`, `Deinitable`, `Movable`, `Copyable`, `ImplicitlyCopyable`, `RegisterPassable`, `TrivialRegisterPassable`, `Equatable`, `Hashable`, `Writable`, `Defaultable`, `Sized`, `Iterable`, `Iterator`. |
| **Ownership** | Convenciones de argumentos: `imm`, `mut`, `out`, `var`, `ref`, `deinit`. |
| **Decorators** | `@fieldwise_init`, `@implicit`, `@inline`, `@staticmethod`, `@deprecated`, `@doc_hidden`. |
| **Operator reference** | Tabla de precedencia y asociatividad de operadores. |

---

## 8. Checklist de revisión rápida

- [ ] ¿Hay `fn`, `alias`, `let`, `@parameter`, `borrowed`, `inout`, `owned`?
  → eliminar y reemplazar (§1).
- [ ] ¿Cada nueva variable tiene `var`? (§2.2)
- [ ] ¿Las funciones que lanzan llevan `raises`? (§2.1)
- [ ] ¿Los literales de colección sin tipo se esperan como `Array`, no `List`? (§2.5)
- [ ] ¿Se usa `s[byte=i]` en lugar de `s[i]`? (§2.5)
- [ ] ¿Los patrones con nombre desnudo usan `==` cuando se pretende comparar? (§2.8)
- [ ] ¿Los enums usan `EnumLike` y `_enum_is_exhaustive` correctamente? (§2.9)
- [ ] ¿Se usa `std.hash` en lugar de `std.hashlib`? (§5.1)
- [ ] ¿Se usa `StringSpan` inmutable y no `MutStringSpan`? (§5.1)
- [ ] ¿Se usa `default_accelerator().is_nvidia_gpu()` en lugar de
  `has_nvidia_gpu_accelerator()`? (§5.1)
- [ ] ¿Se evitan `rebind` innecesarios y casts redundantes? (→ `idiomatic-mojo.md`)
- [ ] ¿Los helpers existentes (`ceildiv`, `align_up`, `divmod`, `sigmoid`, etc.)
  se usan en lugar de matemáticas manuales? (→ `idiomatic-mojo.md`)
- [ ] ¿Los kernels genéricos **no** están limitados a un solo fabricante? (→ `idiomatic-mojo.md`)

---

Para las reglas de estilo detalladas que van más allá de la sintaxis (nombres,
diseño de API, invariantes de hardware, higiene de comentarios/TODOs), consulta
siempre [idiomatic-mojo.md](references/idiomatic-mojo.md).
```