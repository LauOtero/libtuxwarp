# Cambios de versión de Mojo — referencia para escritura de código

Mojo sigue un esquema de versionado semántico adaptado: las versiones **mayores** (1.0, 2.0) pueden introducir cambios incompatibles; las **menores** (1.1, 1.2) añaden funcionalidad de forma retrocompatible; y las **parches** (1.0.1, 1.2.1) contienen correcciones de errores. Las garantías de estabilidad se aplican únicamente al **código fuente**, no al ABI, que aún no es estable.

Este archivo documenta los cambios de las versiones estables que afectan a la sintaxis, la biblioteca estándar y el comportamiento del lenguaje. **Consulta siempre la sección de la versión más reciente (1.2.0) antes de escribir código**, y revisa las secciones de versiones anteriores para entender la procedencia de las construcciones obsoletas.

> **Nota sobre versiones**: la última versión estable es **1.2.0** (22 de octubre de 2026). Existe una compilación *nightly* (1.3.0.dev) con características en desarrollo, pero **no debe usarse como referencia para código de producción**; su sintaxis puede cambiar sin previo aviso.

---

## Mojo 1.2.0 (22 de octubre de 2026)

Esta versión estabiliza el **pattern matching**, hace inmutable `StringSpan`, unifica más APIs de closures y traslada numerosas funciones matemáticas a la GPU. También elimina varias funciones de aceleración y simplifica el hashing.

### Lenguaje

- **Pattern matching estabilizado**: se añaden `match`/`case`, `comptime match`, `if case` y `while case`. Los patrones incluyen literales, tuplas, structs, guardas, *or-patterns*, *wildcards* y enlaces `var`/`ref`. `comptime match` es la forma canónica de dispatch sobre parámetros de tiempo de compilación.
- **List destructuring**: `var [first, *middle, last] = values` y patrones de lista (`case [1, *rest]:`) para colecciones que conforman `Sized` y son indexables.
- **`where <cond> else "<msg>"`**: nueva sintaxis preferida para mensajes de error en cláusulas `where`. La forma antigua `where (<cond>, "<msg>")` se depreciará.
- **`not <Trait>` en conformidades**: permite optar por no conformar un trait, con mensaje opcional (`not Movable else "..."`). Sustituye a `<Trait> where False`.
- **`__async` / `__await`**: `async` y `await` se renombran con doble guion bajo para marcar que el soporte de async sigue **inestable**. Las formas sin prefijo siguen funcionando pero emiten una advertencia.
- **Tupla vacía**: `()` ahora siempre se refiere a un valor de tupla, no a un tipo. El tipo de una tupla vacía se escribe `Tuple[]`.
- **Walrus (`:=`)**: solo puede asignar a una variable existente; ya no declara implícitamente. El código `if var id := map.get(...)` debe reescribirse declarando la variable antes.

### Biblioteca estándar

#### Traits, enums y reflexión

- **Structs que actúan como enums conforman `EnumLike`**: `FastMathFlag`, `TestResult` y otros ahora soportan `match` con `case .NAME` y metadatos de caso.
- **`Writable` para `EnumLike`**: la implementación por defecto imprime el caso activo (`TypeName.case(payload)` o `TypeName.case`) en lugar de los campos.
- **`Defaultable`**: proporciona un `__init__()` por defecto que construye cada campo por reflexión si todos los campos son `Defaultable`.

#### Colecciones, tuplas y spans

- **`Array`**: soporta slicing con slices contiguos, devolviendo un `Span` sobre los elementos seleccionados.
- **`Tuple.first_of[T]()`**: devuelve una referencia al primer elemento de tipo `T`; error de compilación si no existe.
- **`Span`**: nuevos métodos `unsafe_deinit_elements()`, `unsafe_init_with()`, `unsafe_init_copy_from()`, `unsafe_init_move_from()` y `unsafe_assume_init()` para inicialización y destrucción *in place*.

#### Strings, texto y hashing

- **`StringSpan` es inmutable**: se eliminan `MutStringSpan`, `MutStringSlice` y el parámetro `mut` de `StringSpan`. El código que mutaba a través de un span debe actualizarse.
- **`hash_bytes()`**: nuevo nombre para hashear una secuencia de bytes (`ImmSpan[Byte]`). La sobrecarga `hash(ptr, len)` está depreciada. `hash()` conserva su significado para `Hashable`.
- **`std.hashlib` → `std.hash`**: ruta de importación renombrada.
- **`Hasher.finish()`**: ya no toma su argumento por convención móvil. `Hasher` ya no requiere `__init__()`; puede que necesites `Defaultable`.
- **`String.isspace()` → `is_ascii_whitespace()`**: el nombre antiguo sigue funcionando pero está depreciado.
- **`startswith()` / `endswith()`**: ahora cuestan tiempo proporcional al afijo, no a la cadena completa; los casos límite coinciden con Python.

#### SIMD y orden de bytes

- **`from_bytes()` / `as_bytes()`**: usan `Endian.big` / `Endian.little` en lugar de `big_endian: Bool`.
- **`to_endian()` / `from_endian()`**: nuevos métodos para convertir a/desde un orden de bytes dado.
- **`is_big_endian()` / `is_little_endian()`**: depreciados; compara `Endian.native()` con `.big` o `.little`.

#### Funciones matemáticas

- **Más de 20 funciones de `std.math` ahora corren en GPU**: `atan`, `atan2`, `cbrt`, `erfc`, `lgamma`, `log10`, `remainder`, `hypot`, funciones de Bessel (`j0`, `j1`, `y0`, `y1`), `acosh`, `asinh`, `atanh` (float64), `gamma`, `expm1` (float64), `logb`, `nextafter`, `scalb`, `tan`, `log`, `log1p`. La implementación es compartida entre CPU y GPU.
- **`mulwide()` / `mulhi()`**: ya no son exclusivas de GPU.
- **Precisión**: muchas funciones quedan dentro de 1 ulp; los resultados pueden diferir del libm del sistema en el último ulp.

#### Memoria y alineación

- **`Layout` transporta la alineación**: la alineación es un parámetro de tipo `Alignment` (por defecto, la alineación natural del tipo). Se construye con `Alignment.of[T]()` o `Alignment.of_bytes[n]()`. `Allocation` y `ManagedAllocation` la llevan; `ThinAllocation` no (se pasa a `unsafe_with_layout()`).
- **Solo alineaciones de tiempo de compilación**: la alineación dinámica (runtime) se abordará en el futuro.

#### Coordenadas

- **`Coord.product[T: DType]()`**: sobrecarga parametrizada que acumula y devuelve el producto en `T` en lugar de `Coord.DTYPE`.
- **`Coord.replace_dynamic[at](value)`**: contraparte *in-place* de `replace()`; mantiene el tipo de la coordenada.

#### Closures unificados

- **`Tuple.consume_elements()`, `Tuple.deinit_with()`, `VariadicPack.consume_elements()`**: el handler se pasa como **closure de runtime**, no como parámetro de tiempo de compilación. Ejemplo: `t^.consume_elements(handler)` en lugar de `t^.consume_elements[handler]()`.
- **`SIMD.reduce()`**: la función de reducción se pasa como argumento de runtime. `v.reduce(add)` en lugar de `v.reduce[add]()`; `v.reduce[2](add)` en lugar de `v.reduce[add, 2]()`.

#### Otras cambios en la biblioteca

- **`FileDescriptor` → `RawFileDescriptor`**: el descriptor se toma como `c_int`. Los literales enteros siguen funcionando, pero una variable `Int` requiere `c_int()`. El valor `-1` es el nicho, por lo que `Optional[RawFileDescriptor]` tiene el mismo tamaño.
- **`CompilationTarget`**: ahora proporciona métodos predicado como `.is_nvidia_gpu()`, `.is_amd_gpu()`, etc. Las funciones libres `has_*_gpu_accelerator()` fueron **eliminadas**.

### Eliminaciones

- **`has_nvidia_gpu_accelerator()`, `has_amd_gpu_accelerator()`, `has_apple_gpu_accelerator()`**: eliminadas de `std.sys`. Usa `default_accelerator().is_nvidia_gpu()` o el método correspondiente en `CompilationTarget`.
- **`sum()` en `CoordLike`**: eliminado (no tenía sentido sumar extensiones/índices). Usa `product()` si necesitas el número de elementos.
- **`Coord.inner_product()`**: eliminado (tratar coordenadas como vectores euclidianos no tenía sentido).

### Deprecaciones

- **`hash(ptr, len)`**: usa `hash_bytes()`.
- **`String.isspace()` / `StringSpan.isspace()`**: usa `is_ascii_whitespace()`.
- **`is_big_endian()` / `is_little_endian()`**: usa `Endian.native()`.
- **`where (<cond>, "<msg>")`**: usa `where <cond> else "<msg>"`.

---

## Mojo 1.1.0 (17 de septiembre de 2026)

Esta versión completa la limpieza de APIs depreciadas en 1.0, migra más APIs a closures unificados y añade mejoras de rendimiento y estabilización de la biblioteca.

### Lenguaje

- **Declaración implícita de variables**: ahora es un **error**, no una advertencia. El operador walrus (`:=`) solo actualiza una variable existente; no declara una nueva.
- **Walrus (`:=`)**: siempre produce el lado derecho, de forma uniforme para todos los tipos de objetivo.
- **`read` como convención de argumento**: ahora es un **error grave**; usa `imm`.
- **`@parameter` → `@__parameter`**: el decorador en closures paramétricos se renombra a `@__parameter` y solo se usa para closures legacy. Se eliminan `@parameter if` y `@parameter for`; usa `comptime if` y `comptime for`.
- **`where` en tipos de función `thin`**: un tipo de función `thin` ahora puede llevar una cláusula `where` final para restringir sus parámetros.
- **Inferencia contextual de miembros**: `.red`, `.float64`, etc. resuelven contra el tipo esperado. Por ejemplo, `SIMD[.float64, 4]` en lugar de `SIMD[DType.float64, 4]`.
- **`@inline(value)`**: nuevo decorador que selecciona el nivel de inline (`.always`, `.nodebug`, `.never`, `.automatic`).

### Biblioteca estándar

#### Estabilizaciones

- **`String`**: `__init__(out self)`, `__init__(out self, *, capacity_bytes: Int)`, `reserve_bytes(mut self, new_capacity_bytes: Int, /)`.
- **`SIMD`**: `__init__(out self)`, `__eq__(self, rhs: Self) -> Bool`, `__len__(self) -> Int`.
- **`List`**: `append(mut self, var value: Self.T, /)`.

#### Colecciones

- **`Array`**:
  - Conforma a `Comparable` si su tipo de elemento lo hace (orden lexicográfico).
  - Conforma a `Defaultable` si `T` es `Defaultable`.
  - Nuevos métodos `concat()` (requiere `Movable`) y `repeat()` (requiere `Copyable`).
  - Constructor `fill_with=`.
- **`List`**: el tipo de elemento ahora está acotado por `AnyType` en lugar de `Movable`. Nuevo constructor `fill_with=`.
- **`StringDict`**: conforma a `Writable` si su tipo de valor lo hace. `__getitem__()` acepta `StringSpan`.
- **`Counter`**: se puede construir desde cualquier iterable, no solo `List`.

#### Punteros y memoria

- **`MaybeUninit`**: renombrado desde `UnsafeMaybeUninit`. Conforma a `Movable`, `Copyable`, `Deinitable` solo cuando el tipo contenido es trivialmente móvil/copiable/deinitable.
- **`deinit()`**: nueva función libre para cualquier `Deinitable`, que extiende explícitamente el tiempo de vida hasta un punto concreto.
- **`Pointer[T].unsafe_write(def() -> T)`**: nuevo método.
- **`is_trivially_*()`**: depreciados en favor de los predicados `comptime` `IsTriviallyMovable[T]`, `IsTriviallyCopyable[T]`, `IsTriviallyDeinitable[T]` en `std.traits`.

#### Closures unificados (migraciones adicionales)

- **`sort()`, `debug_assert()`, `Span.apply()`**: migrados a closures de runtime.
- **`tile()`, `unswitch()`, `tile_and_unswitch()`, `tile_middle_unswitch_boundaries()`**: el workgroup se pasa como closure final.
- **APIs de benchmarking**: `Bench.bench_function()`, `Bencher.iter()`, `Bencher.iter_preproc()`, `Bench.bench_with_input()`, `Bencher.iter_custom()` ahora toman closures de runtime; se eliminaron las formas con parámetros de tiempo de compilación.

#### Otros

- **`simd`**: el módulo se movió de `std.builtin` a `std.simd`. `from std.builtin.simd import ...` pasa a `from std.simd import ...`.
- **`Coord.replace[at](value)`**: nuevo método que devuelve una `Coord` con el elemento en `at` reemplazado por `value`.
- **`CompilationTarget`**: nuevos predicados `is_arm()`, `is_riscv()`, `is_rv32()`, `is_rv64()`, `has_riscv_extension[...]()`. `is_x86()` ahora informa la arquitectura, no la disponibilidad de SSE4.
- **Interoperabilidad con Python**: `std.python.numpy` maneja arrays multidimensionales (`copy_to_numpy_tensor()`, `from_numpy_tensor()`). Sin límite de argumentos posicionales en funciones expuestas a Python.

### Eliminaciones

- **`fn`, `alias`, `__comptime_assert`**: eliminados definitivamente. Usa `def`, `comptime` y `comptime assert`.
- **`@parameter if` / `@parameter for`**: eliminados. Usa `comptime if` / `comptime for`.
- **`InlineArray`**: alias eliminado; usa `Array`.
- **Alias de orígenes**: `ImmutOrigin` → `ImmOrigin`, `StaticConstantOrigin` → `ImmStaticOrigin`, `ExternalOrigin` → `UntrackedOrigin`, etc..
- **Alias de punteros**: `MutUnsafePointer`, `ImmUnsafePointer`, `ImmutPointer`, `OptionalUnsafePointer` → `MutPointer`, `ImmPointer`, `OptionalPointer`. `UnsafePointer` sigue disponible pero está depreciado en favor de `Pointer`.
- **Alias de `size`**: `SIMD.size`, `Array.size`, `TypeList.size`, `SIMDSize` → `length`, `SIMDLength`.
- **`as_immutable()` / `get_immutable()`**: eliminados; usa `as_imm()`.
- **`ImmutSpan`**: eliminado; usa `ImmSpan`.
- **`String.as_string_slice()`**: eliminado; usa `StringSpan(my_string)`.
- **`ImplicitlyDestructible` / `ImplicitlyDeletable`**: eliminados; usa `Deinitable`.
- **Métodos de transferencia de propiedad**: `List.steal_data()` → `unsafe_take_allocation()`, `OwnedPointer.steal_data()` → `unsafe_take_allocation()`, `OwnedPointer.take()` → `into_inner()`, `Variant.take()` / `unsafe_take()` → `unwrap()` / `unsafe_unwrap()`.
- **Sobrecargas redundantes de `Int`**: eliminadas en `std.bit`, `std.sys`, `std.math.uutils`, `std.math`. Las sobrecargas genéricas de `SIMD` ya aceptan `Int`.

---

## Mojo 1.0.0 (11 de agosto de 2026)

La versión 1.0 estableció las bases de estabilidad del lenguaje y consolidó la sintaxis. Introdujo cambios importantes que aún hoy definen cómo se escribe Mojo.

### Lenguaje

- **`def` unificado**: `def` es ahora la única palabra clave de función. Las funciones `def` ya no lanzan excepciones implícitamente; tienen la misma semántica que `fn` (no lanzan por defecto).
- **`fn` eliminado**: ya no es una palabra clave válida.
- **`var` obligatorio**: declarar una variable sin `var` está depreciado (y en 1.1 pasó a ser un error). `let` no existe.
- **`self` debe ser `Self`**: el parámetro `self` de un método debe tener tipo `Self`; para restringir, usa una cláusula `where`.
- **`**kwargs` debe ser `var **kwargs`**: un `**kwargs` desnudo es un error.
- **Literales de lista construyen `Array`**: `[1, 2, 3]` produce `Array[Int, 3]`, no `List`. Para obtener un `List`, anota el tipo: `var x: List[Int] = [1, 2, 3]`.
- **`lambda`**: nuevas expresiones lambda con tipos obligatorios y sintaxis `lambda (x: Int) -> Int: ...`.
- **Orígenes interiores (experimental)**: `List` y otras colecciones devuelven referencias ligadas a un origen interior, de modo que mutar la colección invalida la referencia y el compilador lo detecta.
- **Igualdad de tipos con `==` / `!=`**: `where` clauses y comparaciones de tipos usan `==`.
- **`where (cond, "msg")`**: nueva sintaxis para mensajes de error en restricciones (deprecada en 1.2 en favor de `where cond else "msg"`).
- **Structs son `Movable` por defecto**: se puede optar por no serlo con `Movable where False`.
- **`size_of()` devuelve el tamaño de asignación**: el tamaño de almacenamiento redondeado a la alineación, lo que corrige corrupción de memoria en colecciones.

### Biblioteca estándar

#### Consolidación de nombres

- **`size` → `length`**: en `SIMD`, `Array`, `TypeList`, etc..
- **`InlineArray` → `Array`**: el tipo de array de tamaño fijo se llama `Array`.
- **`StringSlice` → `StringSpan`**: la vista de cadena se renombra.
- **`ImplicitlyDestructible` → `Deinitable`**: el trait de destrucción se llama `Deinitable`; el destructor se escribe `__deinit__()` (el antiguo `__del__()` está depreciado).
- **`read` → `imm`**: la convención de argumento de solo lectura se llama `imm`.
- **`Int` es un alias de `Scalar[DType.int]`**: los tipos `Int` y `Scalar` se unifican.

#### Punteros

- **`Pointer` y `UnsafePointer` unificados**: ahora hay un solo tipo `Pointer[T, mut, origin]`. La falta de seguridad se marca en la operación (`unsafe_load`, `unsafe_store`, etc.), no en el tipo.
- **`UnsafeAnyOrigin`**: la ampliación implícita a `UnsafeAnyOrigin` está depreciada; los campos de struct ya no pueden ocultar un `UnsafeAnyOrigin`.

#### Colecciones

- **`List`**: los índices negativos fueron eliminados. `lst[-1]` ya no es válido; usa `lst[len(lst) - 1]`.
- **`Optional`**: ya no conforma a `Iterator`; es una colección `Iterable` de 0 o 1 elementos. El código que usaba `Optional` como iterador (por ejemplo, `next(opt)`) ya no compila.
- **`ArcPointer`**: `steal_data()` eliminado; el constructor `ArcPointer(unsafe_from_raw_pointer=...)` ahora toma un puntero al bloque de control.

#### Sistema de importación

- **Imports relativos**: deben usar `from` (`from . import foo`); `import .foo` ya no funciona.
- **Imports absolutos**: `import a.b.c` enlaza `a`, `a.b` y `a.b.c` en el ámbito.
- **Acceso intra-paquete sin `import`**: depreciado; un módulo debe importar explícitamente los símbolos de su propio paquete.
- **Imports de funciones con el mismo nombre**: combinar en un conjunto de sobrecargas está depreciado; una versión futura lo rechazará.

### Estabilización de la biblioteca estándar

Se marcaron como estables los siguientes tipos y sus APIs principales (la lista crece en versiones posteriores):

- Traits: `Deinitable`, `Movable`, `Copyable`, `ImplicitlyCopyable`.
- `Array`, `List`, `Span`.
- `String`, `Bool`.

---

## Resumen de cambios acumulativos que afectan a la escritura de código

| Construcción obsoleta | Reemplazo | Versión |
|-----------------------|-----------|---------|
| `fn` | `def` | 1.0 |
| `alias` | `comptime` | 1.0 |
| `@parameter if` / `@parameter for` | `comptime if` / `comptime for` | 1.1 |
| `let` | `var` | 1.0 |
| `read` (convención) | `imm` | 1.1 |
| `inout` | `mut` | 1.0 |
| `owned` | `var` | 1.0 |
| `__copyinit__` / `__moveinit__` | `__init__(*, copy:)` / `__init__(*, deinit move:)` | 1.0 |
| `Stringable` / `__str__` | `Writable` / `write_to` | 1.0 |
| `DynamicVector[T]` | `List[T]` | 1.0 |
| `InlinedFixedVector[T, N]` | `Array[T, N]` | 1.0 |
| `Tensor[T]` (no en stdlib) | `SIMD`, `List`, `Pointer` | — |
| `MutUnsafePointer` / `ImmUnsafePointer` | `MutPointer` / `ImmPointer` | 1.1 |
| `OptionalUnsafePointer` | `OptionalPointer` | 1.1 |
| `__del__` | `__deinit__` | 1.0 |
| `s[i]` | `s[byte=i]` | 1.0 |
| `s[0:10]` | `s.codepoint_slices()` | 1.0 |
| `constrained(cond, msg)` | `comptime assert cond, msg` | 1.0 |
| `std.hashlib` | `std.hash` | 1.2 |
| `StringSpan` mutable | `StringSpan` inmutable | 1.2 |
| `FileDescriptor` | `RawFileDescriptor` | 1.2 |
| `has_*_gpu_accelerator()` | `default_accelerator().is_nvidia_gpu()` | 1.2 |
| `where (cond, "msg")` | `where cond else "msg"` | 1.2 (deprecación) |
| `async` / `await` | `__async` / `__await` | 1.2 |
| `sum()` en `CoordLike` | `product()` | 1.2 |
| `Coord.inner_product()` | — (eliminado) | 1.2 |
| `hash(ptr, len)` | `hash_bytes()` | 1.2 |
| `is_big_endian()` / `is_little_endian()` | `Endian.native()` | 1.2 |
| `String.isspace()` | `is_ascii_whitespace()` | 1.2 |
