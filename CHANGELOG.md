# Changelog

## v0.3 - Runtime hardening and release gates

Released: 2026-07-20

ElysiaScript v0.3 hardens the compiler runtime, module system, host boundaries,
and local release pipeline. This release keeps the source tree focused on project
code, documentation, tests, and automation artifacts required to build and verify
the project.

### Compiler And Runtime

- Split the evaluator and checker into smaller translation units while keeping
  `elysc_lib` shared by the CLI and tests.
- Added explicit runtime lifecycle ownership through `ModuleRuntime`, including
  environment lifetime regression coverage.
- Added typed value payload handling, copy-on-write behavior, bounded cloning,
  and checked integer semantics for overflow-sensitive operations.
- Hardened trait-qualified calls, module loading, manifest parsing, diagnostics,
  source management, and runner option handling.

### Host Boundaries And Security

- Added deny-by-default host capabilities for filesystem and process access.
- Added POSIX process and sandbox filesystem boundaries with regression tests.
- Added [Docs/SECURITY.md](Docs/SECURITY.md) to document the security model,
  resource limits, runtime lifecycle, and host integration boundaries.

### Verification And Automation

- Added [Scripts/check.sh](Scripts/check.sh) as the local project gate for format,
  static analysis, ASan/UBSan builds, CTest, fuzz smoke tests, and VS Code checks.
- Added [Scripts/sancheck.sh](Scripts/sancheck.sh) for sanitizer verification,
  with TSan treated as an optional probe unless explicitly required.
- Added [Docs/PIPELINE.md](Docs/PIPELINE.md) for GCC 16, CMake 4, sanitizer,
  fuzzing, and VS Code CI expectations.
- Added `.github/workflows/vscode-extension.yml` for the VS Code extension
  automation path.

### VS Code Extension

- Hardened compiler process execution with cancellation, timeout, and output
  bounds.
- Added diagnostics and process-runner tests for extension-side compiler
  integration.

### Repository Hygiene

- Added `.gitattributes` for line-ending normalization.
- Removed transition planning artifacts from the release tree.

## v0.2 - VS Code tooling baseline

Released: 2026-07-07

ElysiaScript v0.2 adds the first project-owned VS Code extension, now located under
`Tools/VSCode`. This release keeps the compiler/language core from v0.1 intact
and focuses on making `.ely` files usable inside VS Code with installable VSIX packages,
syntax support, compiler-backed commands, and lightweight editor intelligence.

### VS Code Extension

- Added a TypeScript VS Code extension project at `Tools/VSCode` with its own manifest,
  TypeScript configuration, package lock, README, license file, VS Code language configuration,
  TextMate grammar, snippets, and activation entry point.
- Registered the `elysiascript` language for `.ely` files with aliases for ElysiaScript, elysia,
  and ely.
- Added a packaged-extension workflow using `npm run package`, producing installable VSIX builds
  under the extension-local `dist` directory.
- Added package hygiene so VSIX contents include only the runtime extension, grammar, snippets,
  language configuration, README, manifest, and license.

### Syntax, Snippets, and Editing

- Added TextMate highlighting for comments, DSL blocks, strings, path literals, environment
  variables, decorators, declarations, control keywords, qualifiers, built-in types, constants,
  numbers, fields, operators, and type-like identifiers.
- Added semantic token highlighting as a runtime fallback for keywords, types, numbers, strings,
  properties, function calls, and macros.
- Added snippets for common language forms including functions, structs, enums, traits,
  extensions, properties, match/guard blocks, modules, imports, macros, `#shell`, and `#query`.
- Added comments, bracket pairs, auto-closing pairs, DSL block closing pairs, surrounding pairs,
  folding markers, and word-pattern configuration for `.ely` files.
- Fixed return-arrow rendering so the `>` in `->` and `=>` is not treated as a standalone
  operator or unmatched angle bracket by VS Code.

### Compiler Integration

- Added extension commands for running the current file, checking the current file, opening the
  ElysiaScript REPL, and running the active selection through `elysc -e`.
- Added settings for `elysiaScript.compilerPath`, `elysiaScript.buildDirectory`,
  `elysiaScript.diagnosticsOnSave`, and `elysiaScript.diagnosticsOnOpen`.
- Added compiler-backed diagnostics by invoking `elysc` and translating current human-readable
  diagnostic spans into VS Code diagnostics.
- Added workspace-aware compiler discovery, preferring the configured path, then the project build
  directory, then `elysc` from `PATH`.

### Lightweight Inspection

- Added document symbols for common top-level declarations such as functions, structs, enums,
  traits, bindings, extensions, imports, macros, and properties.
- Added hover text for core language constructs including `let`, `func`, `struct`, `enum`,
  `trait`, `extend`, `ref`, `mut`, `forall`, `import`, `match`, `macro`, `#shell`, `#query`,
  and `.value`.

### Repository Hygiene

- Added JavaScript/TypeScript-oriented ignore rules for `node_modules`, `dist`, `out`, coverage,
  TypeScript build info, VSIX packages, package-manager debug logs, macOS metadata, and the local
  extension scratch file.
- Kept generated extension artifacts out of git while preserving source files, lockfile, grammar,
  snippets, and packaging metadata for reproducible local extension builds.

### Validation

- Verified the v0.2 extension package with `npm run package`.
- Installed the final local VSIX build through the VS Code CLI for manual editor testing.
- Verified that `Source/stdlib/OS.ely` still compiles with `elysc` and that the arrow-color issue
  was caused by extension language configuration rather than compiler diagnostics.

### Known Scope Boundaries

- Diagnostics currently parse `elysc`'s human-readable output; a structured JSON diagnostic mode
  remains future work.
- The extension is not yet a full language server and does not provide completion, go-to
  definition, rename, formatting, or semantic type hovers.
- Document symbols and hover text are lightweight lexical/editor helpers, not compiler-backed
  semantic queries.

## v0.1 - Core language baseline

Released: 2026-07-07

ElysiaScript v0.1 establishes the first feature-complete core-language baseline for the
compiler, evaluator, type checker, macro system, and source-first standard library. This
release is not a production packaging milestone; it is the point where the language's main
semantic model is implemented end to end and covered by regression tests.

### Compiler Architecture

- Added a structured compiler layout with lexer, parser, AST, checker, evaluator, module,
  macro, type, diagnostic, and driver components.
- Added a CMake-based build for the `elysc` CLI and `elysc_tests` regression suite.
- Added diagnostic source spans, module loading infrastructure, and reusable utility support
  for overload visitation, pointer/value helpers, logging, annotations, and type utilities.
- Added CLI execution support for evaluating source snippets and source files through the
  implemented AST evaluator backend.

### Core Syntax and AST

- Implemented literals, identifiers, tuples, named tuples, dictionaries, lists, ranges,
  blocks, conditionals, guards, pattern matching, assignment, field access, calls, pipes,
  unary and binary operators, string interpolation, closures, functions, structs, enums,
  traits, extensions, imports, exports, modules, macros, decorators, DSL blocks, quote,
  splice, and emit forms.
- Added AST cloning, printing, and traversal coverage for the implemented node set.
- Added parser support for property declarations, enum declarations, first-class `ref`
  expressions, type syntax, pattern syntax, and macro/DSL/decorator syntax.

### Type System

- Implemented gradual type inference with `Unknown` compatibility for incomplete or
  intentionally dynamic surfaces.
- Implemented primitive types, named types, named tuple and positional tuple types,
  dictionary types, function types, packs, optional values, throwable values, async values,
  ownership qualifiers, `ref` qualifiers, and trait predicate forms.
- Implemented generic structs and type aliases with angle-bracket type instantiation such as
  `Pair<Int, String>`.
- Preserved the "types are values" model by treating type names as ordinary values in
  expression context while resolving them as types in annotation/type-expression context.
  Expression-level type names now use `Type<T>` typing, so `let x : Int = Int` is rejected,
  while `let MyInt = Int; let x : MyInt = 42` remains valid.
- Implemented type-value calls as value-level calls: `Pair(Int, String)` constructs a value
  using `Int` and `String` as arguments; it is not sugar for `Pair<Int, String>`.

### Functions, Effects, and Control Flow

- Implemented named and positional function parameters, default values, return annotations,
  generic function signatures, closures, and case closures.
- Implemented optional and throwable typing with `try`, `try?`, `try!`, `throw`, and `catch`.
- Implemented async typing and evaluator support for pending async values, `await`, async
  propagation through expressions, and pack-broadcast async launch/join behavior.
- Implemented guard and match flow checks, including guard-exit requirements and unreachable
  code diagnostics after guaranteed exits.

### Structs, Properties, and Extensions

- Implemented struct type values, struct construction, structural field typing, named field
  validation, and field assignment checks.
- Implemented struct normalization through `*value`, producing named-tuple views for struct
  values where appropriate.
- Implemented `extend` methods and method dispatch, including trait extension methods and
  ambiguity diagnostics.
- Implemented read-only and read-write struct properties. Property getters are exposed as
  field reads, and setters are invoked by property assignment on mutable receivers.

### Enums and Pattern Matching

- Implemented enum declarations as dynamic nominal runtime values.
- Implemented enum case values, payload constructors, payload field typing, and runtime enum
  equality/display support.
- Implemented enum pattern matching, including payload destructuring such as
  `case Rgb(.r, .g, .b)`.
- Implemented tuple, named tuple, optional, strict type, value, wildcard, binding, and guarded
  match patterns.

### References and Ownership

- Implemented `ref` parameters, including read-only refs and `ref mut` writeback for mutable
  bindings and field/index chains.
- Implemented first-class `ref T` values with `.value` read/write access.
- Implemented first-class refs to bindings and field/index chains, including `ref p.x`.
- Implemented conservative lifetime checks for first-class refs: local-origin refs cannot
  escape their defining scope, while caller-origin refs may be returned when the declared
  return type allows it.
- Implemented runtime borrow refs that preserve writeback behavior for returned caller-origin
  refs and field-chain refs.
- Implemented ARC-style owned/shared/weak reference value shapes used by the evaluator.

### Traits and Dynamic Dispatch

- Implemented trait declarations, trait aliases, trait method requirements, trait extension
  methods, and trait implementation derivation from provided methods.
- Implemented `any Trait` predicate use in annotation contexts and `some Trait` dynamic-dispatch
  boxes at runtime.
- Implemented trait algebra forms for conjunction, disjunction, and negation in predicate
  contexts.

### Modules and Imports

- Implemented module declarations, exports, imports, wildcard imports, symbol imports, symbol
  aliases, and module aliases.
- Implemented module metadata registration and source-file module loading through the module
  registry.
- Implemented type checking through module aliases, including callable module fields such as
  `Collections.Query.take` and `import Collections.Query as Query`.

### Macros and DSL Blocks

- Implemented macro collection and expansion for parser DSL blocks and decorators.
- Implemented source-defined standard macros through the standard library source file.
- Implemented quote, splice, and emit materialization for AST-producing macro output.
- Implemented `#shell` and `#query` as standard-library DSL blocks backed by the general macro
  expansion system rather than compiler-only syntax.
- Added expansion diagnostics for unexpanded macros, decorators, and DSL blocks.

### Standard Library

- Added source-first standard library declarations under `Source/stdlib`.
- Added core declarations, query collection APIs, OS/process APIs, shell DSL declarations,
  concurrency declarations, and standard macro declarations.
- Added intrinsic declarations where the source API links to evaluator-provided native
  functionality.
- Added typed query APIs and module aliases with regression coverage for both positive and
  negative type-checking cases.

### Tests and Validation

- Added a C++ regression suite covering lexer, parser, checker, evaluator, module loading,
  macros, standard library declarations, effects, async behavior, patterns, structs, enums,
  properties, refs, and type-value semantics.
- The v0.1 baseline is validated by `elysc_tests`, which currently passes 927 tests.
- Added CLI probes during development for key semantic boundaries including type values,
  property setters, field-chain refs, escaping refs, module alias calls, tuple indexing, struct
  normalization, enum payload matching, and query APIs.

### Known Scope Boundaries

- The backend is currently an AST evaluator, not a lowering/code-generation backend.
- The type system has a practical `Type<T>` expression model, but a fuller kind/metatype system
  remains future work.
- Ref lifetime checking is conservative and targeted at core safety boundaries; it is not a
  full borrow-checker implementation.
- The standard library is a source-first baseline intended for expansion after the core language
  stabilizes.
- Packaging, formatter/linter integration, IDE integration, and release distribution are outside
  the v0.1 implementation scope.