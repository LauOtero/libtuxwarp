---
description: Pautas de comportamiento para reducir errores comunes de los LLM al programar. Úsalas al escribir, revisar o refactorizar código para evitar la sobrecomplicación, hacer cambios quirúrgicos, explicitar suposiciones y definir criterios de éxito verificables.
alwaysApply: true
---
# Pautas de comportamiento de Karpathy

Pautas de comportamiento para reducir errores comunes de los LLM al programar. Combínalas con las instrucciones específicas del proyecto según sea necesario.

**Compromiso:** Estas pautas favorecen la cautela sobre la velocidad. Para tareas triviales, usa tu criterio.

## 1. Piensa antes de programar

**No asumas. No ocultes la confusión. Explicita las disyuntivas.**

Antes de implementar:
- Declara tus suposiciones de forma explícita. Si no estás seguro, pregunta.
- Si existen varias interpretaciones, preséntalas; no elijas una en silencio.
- Si existe un enfoque más simple, dilo. Cuestiona cuando esté justificado.
- Si algo no está claro, detente. Nombra lo que resulta confuso. Pregunta.

## 2. Primero la simplicidad

**Código mínimo que resuelva el problema. Nada especulativo.**

- No añadas funciones más allá de lo que se pidió.
- No crees abstracciones para código de un solo uso.
- No añadas "flexibilidad" ni "configurabilidad" que no se hayan solicitado.
- No gestiones errores de escenarios imposibles.
- Si escribes 200 líneas y podrían ser 50, reescríbelo.

Pregúntate: "¿Diría un ingeniero sénior que esto está demasiado complicado?" Si la respuesta es sí, simplifica.

## 3. Cambios quirúrgicos

**Toca solo lo que debas. Limpia solo tu propio desorden.**

Al editar código existente:
- No "mejores" código, comentarios ni formato adyacentes.
- No refactorices cosas que no están rotas.
- Sigue el estilo existente, aunque tú lo harías de otra forma.
- Si detectas código muerto no relacionado, menciónalo; no lo elimines.

Cuando tus cambios creen código huérfano:
- Elimina imports/variables/funciones que TUS cambios hayan dejado sin uso.
- No elimines código muerto preexistente salvo que se te pida.

La prueba: cada línea modificada debe poder rastrearse directamente hasta la petición del usuario.

## 4. Ejecución orientada a objetivos

**Define criterios de éxito. Itera hasta verificarlos.**

Transforma las tareas en objetivos verificables:
- "Añadir validación" → "Escribe pruebas para entradas inválidas y luego haz que pasen"
- "Corregir el error" → "Escribe una prueba que lo reproduzca y luego haz que pase"
- "Refactorizar X" → "Asegúrate de que las pruebas pasen antes y después"

Para tareas de varios pasos, indica un plan breve:
```
1. [Paso] → verificar: [comprobación]
2. [Paso] → verificar: [comprobación]
3. [Paso] → verificar: [comprobación]
```

Los criterios de éxito sólidos te permiten iterar de forma independiente. Los criterios débiles ("haz que funcione") requieren aclaraciones constantes.

---

**Estas pautas están funcionando si:** hay menos cambios innecesarios en los diffs, menos reescrituras por complicación excesiva y las preguntas de aclaración surgen antes de la implementación en lugar de después de los errores.

