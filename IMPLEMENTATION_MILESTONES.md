# Implementation Milestones

This roadmap tracks the gap between `LANGUAGE.md`, `LANGUAGE_TYPE.md`, and the
current parser/type checker/evaluator implementation. The final project goal is for
the parser, type checker, and evaluator to fully match the semantics described in the
specs. Metaprogramming is deliberately late in the sequence; the immediate priority is

## Milestone Maintenance Protocol

- At the start of each implementation slice, consult this document and choose the next
  step from the roadmap rather than inventing unrelated work.
  changes milestone status or the recommended next step.
- Every implementation wrap-up must include three continuation directions and one

## Baseline

- Lexer/parser cover the current core syntax, including annotations on token kinds,
  `throw`, `self`, DSL-block capture, trait/type expressions, pattern forms, modules,
  imports, traits, extensions, and generic parameters.
- Type checking covers many core type-system rules: optionals, throwable types,
  trait algebra, `any`/`some`, generic constraints, `where`, nominal trait conformance,
  ownership qualifiers, and storage-position restrictions.
- Evaluation covers ordinary expressions, functions/closures, pattern matching,
  error flow, collections, ranges, modules/imports, method dispatch, `some` dynamic
  dispatch, and ownership references.
- Unexpanded DSL blocks and decorators are rejected explicitly. They are not a current
  implementation priority beyond remaining safe placeholders.

## Cross-Cutting Rules

- New behavior must land in parser, checker, evaluator, and spec/tests together when
  it crosses those boundaries.
- Test-language snippets must use only syntax and semantics that are clearly allowed by
  `LANGUAGE.md` and `LANGUAGE_TYPE.md`; ask the user before adding any test that depends
  on a syntax form or design assumption not explicitly specified there.
- Prefer `variant_visit` with `overloads` and concrete lambdas. Use at most one generic
  fallback lambda per visitor; avoid large `if constexpr (std::is_same_v<...>)` chains.
- Keep `clang-format` in the loop for every C++ edit and run the full test suite after
  semantic changes.

## Milestone 1: Parser/AST Shape Completeness

Goal: make every non-metaprogramming syntax form in `LANGUAGE.md` produce the intended
AST with precise diagnostics.

  imports, module visibility modifiers, and remaining pattern forms from section 12.
- Keep completed parser coverage for binding patterns in `let` and default parameter
  values stable as checker/evaluator behavior evolves.
- Ensure AST nodes preserve enough source/context information for checker diagnostics
  and evaluator behavior.
- Add parser tests before checker/evaluator work for each newly completed grammar form.

## Milestone 2: Binding, Mutability, And Call Semantics

Goal: align checker/evaluator behavior for ordinary functions and bindings.

- Maintain pattern destructuring in `let` consistently with `match` semantics.
- Complete `mut` enforcement for nested structures, field/index assignment, and aliasing
  behavior across checker/evaluator.
- Complete `ref` parameter checking and runtime writeback, including diagnostics for
  missing call-site `ref`, immutable arguments to writable refs, named arguments, and
  nested lvalues. The current implementation distinguishes read-only `ref T` parameters
  from writable `ref mut T` parameters. Writable refs support mutable binding refs and
  chained mutable struct field refs (`ref obj.field`, `ref obj.inner.field`) with
  checker/evaluator writeback coverage.
- Design first-class `ref T` as a stack-bounded non-owning reference: no returning refs
  created in the current frame, no escaping closures that capture refs, and aggregate
  lifetimes determined by their youngest contained ref.
- Implement `ref` in conservative phases:
  1. keep `ref` parameters in type-position syntax, with plain `ref T` read-only and
     writable aliases spelled `ref mut T`;
  2. add checker-only lifetime ranks for refs and ref-containing aggregates. The checker
     tracks caller-origin ref parameters explicitly. Directly returning a caller-origin
     `ref` parameter is supported, including through direct ref-returning calls, local alias chains
     of those calls, destructuring aliases, `if`, and `match` branch joins;
     returning tuple/named-tuple/list/dict/struct aggregates containing caller-origin refs, including
     caller-origin refs relayed through direct ref-returning calls, local aliases of those calls, or
     destructuring aliases of aggregate elements/fields, is supported; returning closures or
     aggregates that capture refs is rejected;
  3. reject returning refs created in the current frame once a current-frame ref creation
     syntax/runtime representation exists;
  4. reject escaping closures that capture refs — implemented for direct closure returns and
     ref-capturing closures embedded in tuple/named-tuple/dict aggregates or returned through
     `if`/`match` joins;
  5. only then consider first-class `ref T` runtime values.
- Maintain default parameter values and ensure named/positional argument handling is
  identical in checker and evaluator, including reordered named arguments, omitted
  defaults, rejection of unknown or duplicate named arguments, and parser rejection of
  mixed named/positional parameter declarations.
- Enforce the spec's no-overloading rule with clear duplicate-binding diagnostics for
  same-scope value/function bindings, duplicate named function parameters, and duplicate
  bindings introduced by a single `let`, `match`, or case-closure pattern. Reject duplicate
  named tuple/struct fields and duplicate or unknown struct-constructor fields consistently
  in the checker and evaluator. Reject duplicate trait and extension methods, duplicate
  trait associated types, and associated-type/method name collisions in the shared trait
  member namespace, including duplicate concrete/constrained extension methods across
  separate `extend` blocks. Reject duplicate top-level value/trait/trait-alias names in
  the shared declaration namespace. Keep generic struct instantiation registries scoped so
  inner block shadowing does not overwrite outer generic struct definitions.

## Milestone 3: Type System And Runtime Conformance

Goal: close remaining gaps between `LANGUAGE_TYPE.md` and runtime behavior.

- Reconcile checker/runtime behavior for `some` dynamic dispatch, trait aliases,
  associated types, constrained extensions, and trait-qualified calls.
- Make union, optional, and throwable pattern matching follow the spec in both checker
  and evaluator.
- Finish generic struct/type-alias instantiation semantics so checked programs can also
  run when runtime evaluation is expected.
- Keep storage-position constraints and predicate/concrete type separation explicit in
  diagnostics.

## Milestone 4: Modules, Visibility, And Packages

Goal: make file/module boundaries match section 20 instead of acting as loose runtime
loading helpers.

- Enforce one module declaration per file and top-of-file placement rules in checker and
  evaluator. Imported module files now must declare `module <requested path>` and reject a
  missing or mismatched declaration.
- Implement export/internal/private visibility in checker and evaluator/module registry. Parser
  now rejects declarations that combine `export` and `internal`; evaluator records `export let`
  names in module exports, ModuleRegistry discovers package roots from `package.lang`, and
  `internal let` names are visible to direct, wildcard, and module imports from the same package
  while remaining hidden without a shared package root. Module-private names are rejected when
  explicitly imported.
- Support scoped imports at block/function/module levels with conflict detection and
  alias behavior. Checker now rejects aliased imports that conflict with same-scope
  bindings, traits, trait aliases, or earlier import aliases; checker now loads imported
  module files through ModuleRegistry search paths, checks them, records exported names as
  metadata with static export types, resolves module/wildcard/symbol import names, and
  rejects conflicts before defining imported names with the exported type when known.
  Module aliases are represented as tuple-like bindings, so `import Foo.Bar as FooBar` supports
  `FooBar.name` field access for visible public/internal names. Evaluator rejects resolved
  module/wildcard/symbol imports that would overwrite a local binding, still loads module files
  when the registry only has checker metadata, and resolves `import Module.symbol` by falling
  back from a full module-path lookup to final-segment symbol import when the prefix module exists.
- Package manifest parsing is in place: empty `package.lang` files remain anonymous package
  boundaries, while non-empty manifests support `package Qualified.Name` and optional
  `version "x.y.z"` metadata. Checker, evaluator, runner, and imported source macro expansion all
  reject malformed manifests through the shared ModuleRegistry parser. `internal` visibility remains
  root-based, so metadata does not make two different roots the same package.

## Milestone 5: Error, Optional, And Control-Flow Rigor

Goal: make `throw`, `try`, `try?`, `try!`, `catch`, `guard`, and match exhaustiveness
predictable across static and runtime semantics.

- Ensure throwable type inference and error-type composition match section 13.
  Untagged `throw expr` now infers the error type from `expr`, while explicit `throw TypeName expr`
  uses the type tag as the error type; checker coverage rejects returns whose throwable error type
  does not match the thrown error.
- Add checker coverage for `try?`, `try!`, inline `catch`, and propagation boundaries.
  `try?` now has checker coverage for requiring a throwable operand and evaluator coverage for
  both successful unwrap and thrown-error-to-`nil` conversion.
  Plain `try` propagation is now rejected outside function bodies; inside functions it still
  requires an explicit compatible throwable return or an inferred return hole.
  `try!` now has checker coverage for force-unwrapping throwable values and rejecting
  non-throwable operands, plus evaluator coverage for successful unwrap and runtime failure.
  Inline `catch` now narrows throwable union error types one handled arm at a time: partial
  catches keep the remaining `T?E`, complete catches yield the value type, and non-overlapping
  catch types are rejected.
  Catch handlers must return a value assignable to the original throwable value type; they no longer
  widen `T?E catch ...` into `T | U`. Runtime typed catch arms use the same type-pattern matcher as
  `match`, so union error patterns such as `catch (IOError | ParseError) { ... }` are aligned between
  checker and evaluator.
  Catch-all handler binding syntax `catch { e -> ... }` is now parsed and evaluated; checker
  binds `e` to the remaining error type, and evaluator passes the thrown error value into the
  handler body.
  Spec example catch forms are covered end-to-end: default handlers `catch { ... }` and typed
  arms without bindings `catch IOError { ... }` parse, type-check, narrow, and evaluate in order.
  Explicit throwable return holes such as `Int?_` now infer the error side from propagated plain
  `try` expressions while preserving the annotated value type.
- Improve exhaustiveness/reachability diagnostics for `match`, `guard`, and early return.
  `guard let` now type-checks as optional unwrapping: the bound name gets the inner type,
  annotations are checked against that inner type, and non-optional guard-let values are
  rejected. Evaluator coverage verifies non-nil binding and nil else execution.
  `guard` and `guard let` else blocks now must statically exit via return/throw or an all-exiting
  conditional/match/block; evaluator reports a runtime error if a guard else block falls through.
  Block reachability now rejects statements after statically exiting return/throw/all-exiting
  conditional/match statements, while preserving reachability after normal guard success paths.
  Union `match` expressions now require exhaustive unguarded coverage by strict type patterns
  or a catch-all arm; guarded arms do not count as exhaustive coverage.
  The special guard shape `case x where x is T` is treated as type-test coverage for `T` and narrows
  `x` to `T` in the arm body, matching the optional pattern example in LANGUAGE.md §14 while keeping
  arbitrary boolean guards non-exhaustive.
  Optional and throwable `match` expressions now use the same exhaustiveness path: optionals
  require inner-value plus `Nil` coverage, and throwables require value plus error coverage
  with union error variants checked independently.
  Bare type patterns such as `case : Nil` count toward exhaustiveness, matching LANGUAGE.md examples.
  Evaluator now matches optional and throwable subjects against the same strict type patterns:
  thrown error signals can be handled by `match`, and strict error patterns bind the payload.
  Match and case-closure `where` guards now require Bool in the checker and evaluator; case-closure
  arm patterns are type-checked so guard expressions see their bound pattern types.
  Null coalescing now requires an optional left operand and a fallback assignable to the optional
  inner type. Optional chaining now requires an optional receiver, unwraps the receiver for field
  lookup or method dispatch, and returns an optional field/method-result type; plain field access on
  optional receivers is rejected.
- Keep evaluator signal handling aligned with checker assumptions.

## Milestone 6: Concurrency Semantics

Goal: replace the current simplified `await` behavior with the language-level async
model from section 16.

- Represent `async T` values at runtime instead of treating `await` as plain eval.
  Runtime now has a first-stage lazy `Async` value: `async` return annotations create pending
  values for function calls, `await` forces and caches the suspended call result, and ready async
  values still support implicit propagation. Thrown async results are cached as well, so repeated
  awaits observe the same failure without rerunning the suspended call. True parallel scheduling
  remains follow-up work.
- Enforce that `await` appears only in async-returning contexts.
  Checker now rejects `await` at top level and inside non-`async` returning functions, while still
  unwrapping `async T` operands inside functions returning `async T`.
- Implement implicit async propagation through expressions.
  Checker now propagates `async` through field access and method dispatch: `async T.field` and
  `async T.method()` produce async results, and `async T?` with `?.` preserves both async and
  optional wrapping. The type parser now binds `async T?` as `async (T?)`, keeping `async` outermost.
  Evaluator now mirrors that ready-value propagation for field access and method dispatch: async
  receivers are unwrapped for the operation and the result is rewrapped, with optional-chain nil
  short-circuiting before argument evaluation.
  Ready async propagation now also covers binary arithmetic/comparison/equality and null
  coalescing: async operands are unwrapped for the operation, results are rewrapped, and `??`
  keeps its fallback short-circuit behavior. Logical `and`/`or` now preserve short-circuiting while
  forcing async operands only when needed and caching shared pending operands.
  Unary expressions and `is` type tests now follow the same ready async propagation rule: async
  operands are unwrapped for `-`, `not`, and runtime type checks, then the expression result is
  rewrapped as `async T`/`async Bool`.
  Ready async propagation now covers selected control-flow surfaces where the async value is
  evaluated before branch selection: `if` accepts an `async Bool` condition and returns an async
  result, while `match` unwraps an async subject for pattern checking/evaluation and rewraps the
  selected arm result.
  Guard forms now handle ready async inputs without weakening their exit rules: `guard` accepts
  `async Bool` by checking/evaluating the inner Bool, and `guard let` unwraps `async T?` before
  optional binding.
  Match and case-closure `where` guards now follow the same condition rule: `async Bool` guards are
  forced before checking the Bool result, while async non-Bool guards remain rejected.
  Lazy async calls now preserve nearby runtime semantics across boundaries: awaited async throwable
  failures work with `try?`/`catch` and cache failures, and async functions with `ref mut` arguments
  defer writeback until await while cached awaits avoid duplicate writeback.
  Throwable handling now treats `async T?E` as an async-propagating throwable surface for plain
  `try`, `try?`, and `catch`: the checker validates/narrows against the inner `T?E` while wrapping
  successful handler results back into `async`, and the evaluator forces the pending operand once,
  caches the terminal result, and preserves unhandled async errors for later `await`.
  Pipe expressions now propagate async left-hand values: the checker validates the piped inner type
  against the callee and wraps the result, while the evaluator forces the pending input before
  injection and rewraps plain pipe results.
  Plain function and method arguments now propagate async through calls when passed to non-async
  parameters: the checker validates the awaited inner argument type and wraps the call result, while
  the evaluator forces those arguments before invocation, preserving caching and avoiding duplicate
  side effects even when the callee ignores the argument.
- Define pack broadcast parallel-launch/join behavior and test it independently from
  the standard concurrency library.
  First-stage await-join is implemented for packs/lists of ready async values: checker accepts
  `*async T` and infers `await` as `*T`, while evaluator unwraps each async element or reports a
  runtime error for non-async pack elements. True parallel launch scheduling remains follow-up work.
  The section 16.5 broadcast shape `*(fetch(ids))` is now covered: checker infers `*async T`,
  evaluator produces a pack/list of async calls, and `await` joins it to `*T` by forcing each
  element once. Broadcast-created async calls now launch at broadcast creation through a
  deterministic scheduler entry point with explicit `Pending`/`Running`/`Ready` task state:
  successful values and language-level thrown errors are cached on the async element, repeated
  launch requests are idempotent, and later awaits observe the same result without rerunning. Host
  runtime errors during launch are cached as terminal async failures and surface at launch/await
  instead of leaving a half-consumed pending payload. Async execution now goes through an inline task
  runner boundary so a later host scheduler can replace the `Running` phase once captured
  environments, mutable slots, and ref writeback are isolated for cross-thread use. Environment
  bindings and ref aliases now share lock-protected slots, so lookup/assignment/alias writeback no
  longer access captured scope maps or mutable binding cells without synchronization. Evaluator
  entity registries for traits, methods, constrained extension methods, trait aliases, and trait
  implementations now have a shared lock boundary: definition/update paths and dispatch/snapshot/type
  pattern reads synchronize registry access while copying callable values before executing them.
  Async task execution now has an explicit run-policy dispatch boundary: pending tasks classify their
  captured environment, ref writeback sources, and closure captures before running. The current safe
  policy remains inline-only, but host-worker eligibility is represented in the runtime model so a
  real scheduler can be attached without changing await/launch caching semantics. Module registry
  state and evaluator export/internal-name collection now have synchronization and snapshot accessors,
  so async bodies that touch module/import/export surfaces no longer read or mutate those shared maps
  and sets without a runtime lock.
  A first host-worker-backed path is now attached for tasks classified as `HostWorkerEligible`:
  broadcast launch starts eligible async calls without waiting for completion, while `await` joins the
  worker result and observes the same terminal cache for values, language-level throws, and host
  runtime errors. Worker tasks move callable/argument/ref payloads to local storage under the async
  task lock before executing, and `await` takes ownership of the future before joining, avoiding
  races between launch, await, and terminal cache writes. Tasks with ref writeback sources remain
  inline-only under the policy gate. Launched host tasks are also registered with the owning
  evaluator so evaluator teardown joins workers before AST-backed closures and evaluator state are
  destroyed; dropped async values reset their task handle before async payload fields are destroyed.
  Async closures whose captured environment chain contains mutable bindings are conservatively
  inline-only, preventing parallel read/modify/write races on shared mutable captures while keeping
  pure immutable captures eligible for host workers. Host workers now capture an owned async task
  payload snapshot plus an independent terminal cache instead of directly capturing `AsyncVal&`; the
  await path joins the task and merges that terminal cache back into the async value, preserving the
  existing repeated-await cache semantics while avoiding worker writes into an async value that may
  be destroyed by the caller. Host workers now capture an evaluator-owned executor context rather
  than `this`; the context tracks task handles via weak registry entries, locks live handles at
  shutdown, and only invalidates its evaluator entry point after all live workers have completed.
  Externally retained async
  values whose original evaluator has already shut down now still route through the await merge path
  when a host task handle remains, even if the underlying future was already consumed by executor
  shutdown; retained host-worker success values and runtime errors both merge the independent
  terminal cache into the async value on a later force. Worker eligibility now has direct policy
  coverage on both sides of the boundary: immutable-capture broadcast tasks assert
  `HostWorkerEligible`, while mutable-capture broadcast tasks and ref-mut async calls assert
  `InlineOnly`. Evaluator program execution now takes ownership of the parsed AST, while closure
  executable fragment references own deep-cloned AST fragments for body/default/case-arm nodes.
  Pending async tasks rely on the callable payload's owned fragment handles instead of an outer
  `AsyncVal` AST keepalive, so externally retained async values and imported module-file functions
  survive loader/evaluator teardown without test-only AST lifetime scaffolding.
  Struct type runtime metadata no longer points into AST field lists; it owns the constructor
  field-name list directly, so imported module-file struct constructors no longer require AST-backed
  type metadata. Closure runtime metadata now also owns function parameter metadata, return/parameter
  type annotation snapshots, and case-closure arm pointer triples instead of pointing at AST vectors
  or type annotation nodes.
  Milestone 6 hardening validation: async-focused suite passed 107/107, full suite passed 905/905,
  and CLI smokes accept async throwable `try?`/`catch` while rejecting unhandled error mismatches.

## Milestone 7: Standard Library And OS Surface

Goal: make the language's documented library-facing features usable after core
semantics are stable.

- Fill query pipeline library operations before implementing `#query` sugar.
- Implement path/environment/process values according to section 19.
- Add shell-command library functions before considering the `#shell` DSL.
- Keep standard-library features ordinary language code where possible.
- Phase 0 standard-library foundation is in place: native builtin closures now return a
  `NativeCallResult` that can represent ordinary values, language-level throws, or host runtime
  errors before conversion back into `EvalResult`; existing value-returning builtins are wrapped for
  compatibility. The checker now registers conservative signatures for existing core builtins, using
  precise return types where stable and gradual `Unknown` placeholders for vararg/high-order
  collection functions that need later generic/query typing.
- Phase 1 Path/Environment support is in place: `Path` creation expands `~`/`~/...` from `HOME`
  while preserving `.` and `..` as relative path literals, `/` path concatenation is aligned between
  checker and evaluator for `Path/Path`, `Path/String`, and `String/Path`, and non-`/` arithmetic on
  paths is rejected by the checker. `$NAME` remains typed/evaluated as `String?`, and ordinary
  `env(name)` / `envOr(name, fallback)` helpers are available with checker signatures.
- Phase 2 `ProcessResult` / `IOError` shape is in place: native helpers can construct a
  `ProcessResult` struct-instance value with `stdout`, `stderr`, and `code` fields; `IOError` remains
  a nominal error tag compatible with existing `throw IOError` semantics while checker/evaluator
  field access exposes `message`, `code`, and optional `path` payload fields. A `failIO(message)`
  native-result helper exercises the Phase 0 throwable ABI with a `String?IOError` signature, so
  later OS functions can return typed `T?IOError` failures through the same path.
- Phase 3 side-effect-free filesystem helpers are in place: `pwd()` returns `Path?IOError` via the
  native-result throwable ABI, while `exists(path)`, `isFile(path)`, and `isDir(path)` expose ordinary
  `Bool` filesystem queries using `std::filesystem` error-code APIs so missing/inaccessible paths do
  not throw host exceptions. Checker signatures require `Path` arguments and preserve the typed
  `pwd` throwable result.
- Phase 4 effectful filesystem helpers are in place: `ls(path) -> *Path?IOError` returns sorted
  directory entries as `Path` values, `cat(*paths Path) -> String?IOError` concatenates one or more
  path arguments, `mkdir(path, recursive) -> Path?IOError` creates a directory tree when requested,
  and `cd(path) -> Path?IOError` changes cwd while returning the previous cwd for restoration. These
  helpers use typed `IOError` throws for host failures, and the checker now supports a final `*T`
  function parameter consuming multiple positional call arguments so `cat(path1, path2)` type-checks
  as the documented pack-parameter shape.
- Phase 5 process/shell library helpers are in place: `run(command) -> ProcessResult?IOError`
  executes an ordinary shell command and captures stdout, stderr, and exit code in the Phase 2
  `ProcessResult` shape without treating non-zero process exits as language throws. `grep(pattern,
  path) -> *String?IOError` completes the documented common shell-command surface for line matching
  as a typed library function. Both helpers use typed `IOError` failures for host-level launch/read
  errors and remain ordinary builtins rather than introducing `#shell` DSL syntax.
- Phase 6 eager query-pipeline helpers are in place as ordinary list-backed builtins before any
  `#query` DSL work: existing `filter`, `map`, `reduce`, and `collect` are joined by `flatMap`,
  `sort`, `groupBy`, `zip`, `take`, `drop`, and `forEach`. These helpers mirror the documented
  Section 17 operation names while using the current eager `*T` runtime representation rather than a
  lazy `Query(T)` wrapper. Checker entries are conservative where generic/lazy query typing is still
  pending, with concrete arity/type checks for simple integer-count operations.
- Phase 7 standard-library module surface is in place for the accumulated ordinary helpers. When a
  `ModuleRegistry` is attached, the evaluator now registers runtime builtin modules and the checker
  registers matching export metadata for `OS`, `OS.Shell`, and `Collections.Query`. This keeps the
  global builtin compatibility path intact while enabling imports such as `import OS as OS` and
  `import Collections.Query as Query` to access the same helpers through module aliases. The surface
  deliberately stays on ordinary modules; nested symbol-import refinement and lazy `Query(T)` remain
  separate follow-ups.
- Phase 8 source-first standard-library layout is in place. Public standard-library surfaces now
  have `.ely` declaration files under `Source/stdlib`: `Core`, `OS`, `OS.Shell`,
  `Collections.Query`, `Concurrency`, and `Std.Macros`. The ordinary helper modules use
  `export intrinsic let name : Signature =` declarations so users can read the API contract while
  the current implementation remains linked to C++ native closures. The C++ checker/evaluator
  intrinsic module registry now also exposes `Core`, covering conversion, printing, math, basic
  collection, string, and predicate helpers through `import Core as Core`. `Source/stdlib/README.md`
  records the library layering plan and the intrinsic declaration convention. `run_source` and the
  REPL now create a default module registry when callers do not provide one, so CLI inline code and
  interactive sessions can import the intrinsic standard modules through the same path as script
  files and tests.
- Phase 9 standard-library declaration polish is in place: `intrinsic let` declarations may now omit
  the trailing `=`, while the old empty-equals spelling remains parser-compatible. Standard-library
  `.ely` declarations have been migrated to the cleaner form. `Collections.Query.ely` now declares
  the collection/query trait surface plus generic `*T`-based operation signatures instead of the
  earlier `(Any, Any) -> Any` placeholders. The checker also has stronger eager-query signatures for
  the stable pack operations (`filter`, `map`, `reduce`, `collect`, `take`, `drop`, `first`, `last`)
  while legacy global helpers that exceed current closure inference remain gradual.

## Milestone 8: Metaprogramming And DSLs

Goal: implement section 18 after core semantics, modules, and runtime values are stable.

- Phase 0 builds the first expansion boundary: a shared macro expansion pass runs before checker and
  evaluator processing, rewriting parser DSL blocks through a `MacroRegistry` while leaving unknown,
  malformed, declaration, type, and pattern DSL blocks on the existing unexpanded-error path. The
  registry also has a decorator entry point, preserving current decorator fallback behavior until
  static AST execution lands. Standard `#shell` and `#query` are now defined as ordinary standard
  library macro source in `Source/stdlib/Std/Macros.ely`: `shell` declares an all-token capture that
  emits `run(...)`, and `query` declares a small token grammar plus emit templates that lower to the
  Milestone 7 eager helpers. The C++ layer supplies generic source loading, grammar matching, and
  emit-template parsing rather than hardcoding the `shell`/`query` plugin names or expansion shapes.
- Phase 1 hardens the expansion pass with a complete child-node traversal, expansion-time
  diagnostics for registered parser DSLs that fail context, grammar, capture, or emit parsing, and
  source-span preservation for generated nodes. Emitted AST nodes currently inherit the invocation
  span of the DSL block, so downstream checker/evaluator errors point at the macro call site instead
  of synthetic `<macro-expansion>` source. Malformed registered DSLs now report macro diagnostics
  before checker/evaluator fallback, while unknown DSL names keep the existing unexpanded safety
  path.
- Phase 2 introduces a real `TokenStream` abstraction for standard and user DSL expanders, with
  `peek`, `next`, `expect`, `match`, `checkpoint`, and `restore` plus text-oriented helpers used by
  DSL-local keywords. The source-defined grammar matcher now consumes tokens through `TokenStream`
  checkpoints rather than direct index mutation. Standard `#query` has moved to a source-defined
  pipeline shape: it starts from `collect(source)`, conditionally applies source-declared `where`,
  `order by`, `take`, and `drop` transform templates, then maps the projection. This keeps richer
  query lowering data-driven in `Source/stdlib/Std/Macros.ely` while leaving full static
  `TokenStream` execution for a later phase.
- Phase 3 adds expansion context checks and AST category predicates (`isExprNode`, `isDeclNode`,
  `isTypeNode`, `isPatternNode`). Parser DSL output is now parsed according to the captured context:
  expression blocks parse expression source, type blocks parse type source, pattern blocks parse
  pattern source, and declaration blocks parse exactly one top-level declaration. The expander then
  validates the emitted AST category before replacement, so a declaration-position DSL that emits an
  expression reports a macro diagnostic instead of leaking to checker/evaluator fallback. Type and
  pattern parser DSL expansion are covered through custom registry tests.
- Phase 4 implements the quote/splice/emit foundation described in LANGUAGE section 18 for static
  AST construction, still limited to built-in expanders until the static execution model is defined.
  The AST now represents `QuoteExpr`, `SpliceExpr`, and `EmitExpr`; the parser recognizes
  `quote { ... }`, `splice(node)`, and `emit(node)` without reserving new lexer keywords. Built-in
  parser DSL expansion can materialize quote output into ordinary AST and validate it with the Phase
  3 category predicates. `splice` and `emit` are parsed and cloned, but ordinary checker/evaluator
  paths reject them with deterministic macro-context diagnostics until static AST execution and
  declaration injection semantics exist. Standard source-defined `#shell` and `#query` now emit
  quote templates from `Std.Macros` and materialize through this path.
- Phase 5 adds decorator expansion boundaries. `DecoratorMacro` now supports source-defined
  registration through `decorator(...)`, default metadata lowering to `ScopedAnnot`, and optional
  declaration emit templates that parse/materialize `quote { ... }` output through the same Phase 4
  quote path and Phase 3 declaration-category validation. Unknown decorators still preserve the
  existing unexpanded checker/evaluator errors. The standard macro source defines `@command` as a
  metadata decorator, so it expands before checker/evaluator while remaining ordinary source-defined
  macro code.
- Phase 6 exposes user-defined parser plugins through a controlled declarative static context. The
  checker/evaluator now run program-level macro expansion: load standard macros, collect top-level
  `static let name = parserDsl(...)` and `static let name = decorator(...)` definitions from the
  current program, remove those macro definitions from the executable top-level block, and expand the
  remaining AST before type checking or evaluation. This keeps expansion deterministic and side-effect
  free while user-defined DSL blocks and decorators behave like standard source-defined macros.
  Expansion diagnostics for malformed user DSL invocations are emitted before checker fallback, and
  tests prove user macro definitions do not execute at runtime. Full arbitrary `static func`
  execution remains a later extension on top of this controlled context.
- Phase 7 syntax groundwork aligns the parser and AST with the macro/static split from LANGUAGE
  section 18. The lexer now recognizes `macro` and macro-only `emit` as keywords, the AST represents
  `MacroDecl` and `EmitDecl`, parser DSL blocks and decorators accept qualified names such as
  `#Queries.query` and `@CLI.command`, and `export macro name = ...` parses as a macro declaration in
  the macro namespace. The parser also accepts the new `emit`, `emit ast`, and `emit quote { ... }`
  forms while preserving legacy `emit(node)` as an `EmitExpr` for compatibility diagnostics. Dot-name
  parsing accepts keyword-shaped member names so existing `.emit` macro-constructor arguments remain
  valid after `emit` becomes a keyword.
- Phase 8 macro-definition collection migrates the declarative source macro path to the new syntax.
  Program expansion now collects `macro name = parseDsl(...)`, `export macro name = parseDsl(...)`,
  and `macro name = decorator()` declarations into the same `MacroRegistry` used by the earlier
  `static let name = parserDsl(...)` compatibility form. `parseDsl(...)` is the normative parser DSL
  constructor, while `parserDsl(...)` remains accepted as an alias. Declarative macro declarations are
  removed from top-level execution after collection, so they have no runtime side effects. Function-
  shaped macros are intentionally left on the later static-execution path and produce explicit
  checker/evaluator diagnostics instead of being treated as declarative macros. Standard macros in
  `Std/Macros.ely` now use `export macro shell/query/command = ...` source syntax.
- Phase 9 adds recursive expansion worklists on top of the frozen macro registry for an expansion
  round. Generated AST is checked for illegal generated macro declarations, receives invocation spans,
  and is immediately expanded again so already-visible parser DSLs and decorators can compose. A depth
  limit reports deterministic diagnostics with the active macro stack when expansion recurses too far.
- Phase 10 wires exported source macros through module imports before checker/evaluator semantic work.
  Program macro expansion now uses the attached `ModuleRegistry` search paths to parse imported module
  files, collect only `export macro`/exported compatibility static macro definitions into the frozen
  registry, and then expand the current program. This keeps ordinary module evaluation unchanged while
  allowing imported source macro modules to provide parser DSLs and decorators at expansion time.
- Phase 11 implements the first hygiene layer for quote-introduced definitions. Materialized quote
  output now freshens `let` declaration names with a per-quote scope and rewrites quote-local
  references to those names before generated AST is inserted, so generated declarations do not collide
  with caller declarations at the same insertion site.
- Phase 12 adds the first static execution path for function-shaped decorator macros. `macro name =
  func (.decl DeclNode) -> *DeclNode { ... }` declarations are collected before checker/evaluator
  runtime work, removed from top-level execution, and executed by a restricted macro interpreter for
  decorator expansion. The initial interpreter supports the decorated `decl` parameter, returning that
  declaration, macro-only `emit`, and `emit quote { ... }` declaration injection.
- Phase 13 completes the remaining macro follow-up foundation. Quote materialization now supports
  multi-declaration declaration blocks, `splice(decl)` for static AST bindings, and backtick-escaped
  quote names that intentionally bypass hygiene. Function-shaped parser DSL macros are collected from
  `macro name = func (.tokens TokenStream) -> ASTNode { ... }` and can expand `#name` DSL blocks by
  returning quote-built AST. Function-shaped macros now share a small static AST executor with
  let-bound AST values, identifier returns, quote materialization, and `emit` support. Imported
  function decorator and parser DSL macros can also reference private definition-site helper
  declarations; those helpers are hidden, rewritten, and emitted or block-wrapped ahead of the macro
  expansion.

## Recommended Next Step

Milestone 5 is complete enough to serve as the stable error/optional/control-flow foundation:
throwable inference and propagation, `try`/`try?`/`try!`, catch narrowing, guard exit rules, match
exhaustiveness, optional chaining, and null coalescing all have checker/evaluator coverage and CLI
smoke validation. The next core-language target should be Milestone 6 residual concurrency rigor:
audit async propagation and host-worker task behavior against LANGUAGE.md section 16 before expanding
macro static execution further.