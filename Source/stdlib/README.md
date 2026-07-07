# ElysiaScript Standard Library Plan

The standard library is source-first: public module surfaces live in `.ely` files so users can read the intended API, import paths, and type contracts. Implementations may be marked `intrinsic` when the body is supplied by the C++ runtime.

## Layers

1. `Core`
   - Primitive conversion, printing, string helpers, collection primitives, and predicates.
   - Current status: declared in `Core.ely`; implemented by C++ intrinsic builtins while the global compatibility path remains available.

2. `OS`
   - Paths, environment variables, filesystem queries, filesystem effects, process results, and typed `IOError` helpers.
   - Current status: declared in `OS.ely`; implemented by C++ intrinsic builtins.

3. `OS.Shell`
   - Shell/process convenience functions that are ordinary library calls. `#shell` lowers to this layer.
   - Current status: declared in `OS/Shell.ely`; implemented by C++ intrinsic builtins.

4. `Collections.Query`
   - Eager list-backed query operations that provide the target surface for `#query` before a lazy `Query(T)` runtime wrapper exists.
   - Current status: declared in `Collections/Query.ely` with trait/generic signatures; implemented by C++ intrinsic builtins over the current eager `*T` representation.

5. `Concurrency`
   - Library-level task, synchronization, channel, and atomic abstractions layered above language-level `async`/`await`.
   - Current status: initial intrinsic API sketch in `Concurrency.ely`; implementation remains future work.

6. `Std.Macros`
   - Standard parser DSLs and decorators, including `#shell`, `#query`, and `@command`.
   - Current status: implemented as source macros and embedded into the compiler build.

## Intrinsic Declaration Convention

An intrinsic declaration has a public type contract but no ElysiaScript body:

```elysia
export intrinsic let pwd : () -> Path?IOError
```

The checker and evaluator may link such declarations to C++ native closures. Once a function can be written in ordinary ElysiaScript, the `intrinsic` marker should be removed and the body should move into source.
The older compatibility spelling with a trailing `=` is still parsed, but new standard-library declarations should omit it.
