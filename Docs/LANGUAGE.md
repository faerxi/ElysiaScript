# Language Specification

> **Status:** Design complete — v0.1 draft
> **Note:** This document is the authoritative reference for the language design. Standard library details and compiler internals are out of scope here. For parser-level grammar, see [GRAMMAR.md](GRAMMAR.md).

---

## Table of Contents

1. [Philosophy](#1-philosophy)
2. [Execution Model](#2-execution-model)
3. [Lexical Conventions](#3-lexical-conventions)
4. [Types](#4-types)
5. [Bindings and Mutability](#5-bindings-and-mutability)
6. [Expressions and Blocks](#6-expressions-and-blocks)
7. [Functions and Closures](#7-functions-and-closures)
8. [Tuples and Lists](#8-tuples-and-lists)
9. [Structs](#9-structs)
10. [Traits and Extensions](#10-traits-and-extensions)
11. [Generics](#11-generics)
12. [Pattern Matching](#12-pattern-matching)
13. [Error Handling](#13-error-handling)
14. [Optionals](#14-optionals)
15. [Union Types](#15-union-types)
16. [Concurrency](#16-concurrency)
17. [Query System](#17-query-system)
18. [Metaprogramming](#18-metaprogramming)
19. [OS Integration](#19-os-integration)
20. [Modules](#20-modules)
21. [Standard Library Overview](#21-standard-library-overview)

---

## 1. Philosophy

The language is designed around five core principles:

1. **Everything is an expression.** Blocks, conditionals, matches, and function bodies all produce values.
2. **Everything is a list.** Parentheses are grouping. Nesting is always flattened. Named fields are the only nesting boundary.
3. **Types are values.** Types, traits, and type combinators are first-class. Metaprogramming operates on the same structures as the program itself.
4. **Effects are type qualifiers.** Nullability (`T?`), failure (`T?E`), and asynchrony (`async T`) are type-level properties, not control flow mechanisms.
5. **Minimal language, rich library.** The language core is small. Shell integration, query comprehensions, serialization, and concurrency utilities are library features built on the language's metaprogramming foundations.

---

## 2. Execution Model

The language targets three execution contexts sharing a common foundation:

| Context | Mechanism |
|---|---|
| Production | Native compiled (ahead-of-time) |
| REPL | AST-evaluator (interpreted) |
| Compile-time (`static`) | AST-evaluator (during compilation) |

The AST-evaluator is not a separate interpreter — it is a defined subset of the language used consistently across REPL and compile-time execution.

---

## 3. Lexical Conventions

### 3.1 Semicolons

Semicolons are optional at the end of a line. They are required to separate multiple statements or case clauses on the same line:

```
let x = 1; let y = 2    // two bindings on one line
```

### 3.2 Comments

```
// single line comment

/* multi-line
   comment */
```

### 3.3 Literals

**Integer:**
```
42
0xFF
0b1010
```

**Float:**
```
3.14
1.0e-9
```

**String** — double quotes, with closure-generating interpolation:
```
"hello world"
"x = {x * 2}"           // no-arg interpolation — eager String
"result = {y -> y * y}" // with-arg interpolation — closure (T) -> String
```

**Path** — single quotes:
```
'usr/local/bin'
'~/Documents'
'.'
'..'
```

**Boolean:**
```
true
false
```

**Dictionary:**
```
["abc" 42, "def" 123]   // [String Int] dictionary
```

### 3.4 Reserved literals

| Literal | Meaning |
|---|---|
| `'~'` | Home directory path |
| `'.'` | Current directory path |
| `'..'` | Parent directory path |
| `true` / `false` | Boolean values |
| `empty` | Empty collection (context-typed) |

### 3.5 Identifiers

Standard Unicode identifiers. Backtick-escaped identifiers allow reserved keywords as names:

```
let `func` = "the string func"
let `for` = 42
```

### 3.6 Environment variables

`$NAME` at expression level refers to an environment variable, yielding `String?`:

```
let home = $HOME       // String?
let path = $PATH       // String?
```

Lexically distinct from closure argument shorthands: `$` followed by a digit or `(` is a closure argument accessor; `$` followed by a letter is an environment variable.

---

## 4. Types

### 4.1 Primitive types

All primitive types are intrinsic library structs — they have normal signatures visible to the type system but their implementations are compiler-provided:

```
intrinsic let Int    = struct (...)
intrinsic let Float  = struct (...)
intrinsic let Bool   = struct (...)
intrinsic let String = struct (...)
intrinsic let Char   = struct (...)
```

### 4.2 Type qualifiers

Type qualifiers compose with any base type:

| Qualifier | Syntax | Meaning |
|---|---|---|
| Optional | `T?` | Value of type T, or Nil |
| Throwable | `T?E` | Value of type T, or error of type E |
| Async | `async T` | Pending value of type T |
| Mutable | `mut T` | Mutable binding of type T |
| Pack | `*T` | Zero or more values of type T |
| Owned | `owned T` | Uniquely owned reference |
| Shared | `shared T` | Reference-counted shared reference |
| Weak | `weak T` | Non-owning weak reference, yields `T?` on access |

Qualifiers compose:

```
async T?E         // pending value that may fail
mut *Int          // mutable pack of Ints
owned mut MyStruct // uniquely owned mutable struct
```

### 4.3 Union types

`T | U` is a built-in union type — a value that is either `T` or `U`:

```
Int | String           // either Int or String
Int | String | Bool    // three-way union
```

`T?` is sugar for `T | Nil`. `T?E` is a distinct throwable type (not sugar for `T | E`) with special grammar support.

### 4.4 Function types

Function types are expressed as argument type list and return type:

```
(Int) -> String           // one Int argument, returns String
(Int, String) -> Bool     // two positional arguments
(.x Int, .y Int) -> Float // named arguments
() -> Int                 // no arguments, returns Int
<forall T> T -> T         // generic function type
```

### 4.5 Dictionary types

```
[String Int]      // dictionary from String keys to Int values
[K V]             // generic dictionary
```

### 4.6 `_` in type expressions

`_` is a type wildcard — the compiler deduces the omitted type:

```
let x : _ = 42             // fully inferred
let x : _?IOError = op()   // value type inferred, error explicit
let x : Int?_ = op()       // value explicit, error inferred
```

`_` must be uniquely inferrable; otherwise it is a compile error.

### 4.7 Reference qualifiers

```
let x : owned MyStruct = ...    // unique ownership
let y : shared MyStruct = x     // shared, refcount incremented
let z : weak MyStruct = y       // weak observer; access yields MyStruct?
```

ARC (automatic reference counting) manages `shared` and `weak` lifetimes. `owned` is released when it goes out of scope.

---

## 5. Bindings and Mutability

### 5.1 `let` bindings

All bindings use `let`. There is no `var`:

```
let x = 42
let name = "Alice"
```

The binding position may also be any pattern. This destructures the assigned
value using the same pattern semantics as `match`:

```
let (u, v%(.x, .y)) = (42, (.x 0, .y "abc"))
let (.x%(a, b), .y) = (.x (42, 0), .y "abc")
```

### 5.2 `use` aliases

`use` defines a non-strict alias. Type aliases expand to the right-hand side instead of
creating a distinct type identity:

```
use Point = Pair<Float, Float>
let origin : Point = Pair(.first 0.0, .second 0.0)
```

Function-like `use` declarations are typed expression aliases. The declaration expands to
ordinary code and the parameter annotations are checked at call sites:

```
use max(x : Int, y : Int) = if x > y { x } else { y }
let n : Int = max(4, 9)
```

### 5.3 Mutability via `mut`

Mutability is a type qualifier, not a binding modifier:

```
let x : mut Int = 5
x = 6                    // valid — x is mut Int

let xs : mut [Int] = (1, 2, 3)    // mutable list structure
let ys : [mut Int] = (1, 2, 3)    // immutable structure, mutable elements
let zs : mut [mut Int] = (1, 2, 3) // both mutable
xs.0 = 9                          // valid — index assignment is rooted in mut xs
```

`mut` applies independently at each level of a type.

### 5.3 `static let`

Compile-time constants — value fully resolved during compilation:

```
static let MaxSize = 1024
static let Pi = 3.14159
static let DefaultName = "app"
```

`static let` is for compile-time values, not macro definitions. Its initializer
may only depend on values visible in the compile-time environment. A `static let`
value may be used by runtime code when the value is runtime-reifiable, such as a
number, string, path, tuple, struct value, or function that does not close over
macro-only facilities.

Metaprogramming facilities such as `quote`, `splice`, `emit`, `TokenStream`, and
AST reflection are not allowed in `static let` initializers. Parser DSLs and
decorators are declared with `macro`, not `static let`.

---

## 6. Expressions and Blocks

### 6.1 Everything is an expression

Every construct produces a value. Blocks evaluate to their last expression:

```
let result = {
    let x = computeX()
    let y = computeY()
    x + y           // block evaluates to this
}
```

### 6.2 Block evaluation rules

| Context | Behavior |
|---|---|
| Value position | Auto-evaluated — `{ expr }` yields `T`, not `() -> T` |
| Argument position | Auto-evaluated unless expected type is `() -> T` |
| `func` body | Preserved as closure body |
| `lazy {}` | Explicit thunk — preserves as `() -> T` |

```
let x = { 42 }           // Int — auto-evaluated
let f = lazy { 42 }      // () -> Int — explicit thunk
```

### 6.3 Conditionals

`if` and `else` are expressions:

```
let label = if score > 90 { "A" } else { "B" }
```

Multi-branch:
```
let grade =
    if score >= 90 { "A" }
    else if score >= 80 { "B" }
    else if score >= 70 { "C" }
    else { "F" }
```

### 6.4 `guard`

`guard` asserts a condition is true, otherwise executes an early-exit block:

```
guard x > 0 else { return -1 }
guard let user = findUser(id) else { return throw NotFound }
```

### 6.5 `is` operator

Runtime and compile-time type/trait testing:

```
x is Int            // Bool — is x exactly Int?
x is any Comparable // Bool — does x implement Comparable?
T is Comparable     // compile-time — does type T satisfy Comparable?
```

---

## 7. Functions and Closures

### 7.1 Functions as `let` bindings

Functions are first-class values bound with `let`:

```
let double = func (.x Int) -> Int { x * 2 }
let greet = func (.name String) -> String { "Hello, {name}" }
```

### 7.2 `func` expression

```
func (paramDecl) -> ReturnType { body }
```

Function application is whitespace application, as in Haskell. `f x y` means
`(f x) y`, and is distinct from `f (x, y)`. Parenthesized argument lists remain
available for grouping positional or named arguments: `f(1, 2)` and
`f(.x 1, .y 2)`.

### 7.3 Closure expressions

Closures are the lightweight alternative to `func`. Arguments are always positional:

```
{ x -> x + 1 }                // one argument
{ x, y -> x + y }             // two positional arguments
{ $0 + 1 }                    // shorthand: $0 is first argument
{ $0 + $1 }                   // shorthand: two arguments
```

### 7.4 Closure argument shorthands

Inside a closure, `$` is a list of all arguments:

| Syntax | Meaning |
|---|---|
| `$0` | First argument — sugar for `$[0]` |
| `$1` | Second argument — sugar for `$[1]` |
| `$(expr)` | nth argument — dynamic index, returns `some Any` |
| `$` | Full argument list as `[T]` or `[some Any]` |

`$0`, `$1` etc. retain static types. `$(expr)` returns `some Any`.

### 7.5 Named vs positional parameters

A function is either fully named or fully positional — never mixed:

```
// Named — arguments in any order
let f = func (.x Int, .y String) -> Bool { ... }
f(.y "hello", .x 42)     // any order
f(.x 42, .y "hello")     // any order

// Positional — arguments in declaration order
let g = func (Int, String) -> Bool { ... }
g(42, "hello")          // must be in order
```

Bare `x 42` is always parsed as function application. Named arguments and named
tuple fields require a dot prefix: `.x 42`.

### 7.6 `ref` parameters

`ref` is a non-owning reference-passing form for avoiding unnecessary copies across
nearby stack frames. In the conservative v0 implementation it is allowed on function
parameters. A plain `ref T` parameter is read-only: the caller marks the argument with
`ref`, and the callee may read the referenced value without copying it. A writable
reference is written `ref mut T`; the caller argument must be a mutable lvalue, and
assignment through the parameter writes back to the original binding, field, or index:

```
let get = func (.x ref Int) -> Int { x }
get(.x ref value)

let increment = func (.x ref mut Int) -> () { x = x + 1 }
increment(.x ref counter)
```

`ref` and `mut` are intentionally orthogonal: `mut` controls whether a binding or
stored value may be assigned, while `ref` controls whether a function parameter aliases
caller storage. Like `mut`, `owned`, `shared`, and `weak`, `ref` is written in type
position: `x : ref Int`, `.x ref Int`, `(.x ref Int)`, or `.x ref mut Int`. A `ref mut`
argument must be a mutable binding or a field/index chain rooted in one; a plain `ref`
argument does not require mutable storage. First-class `ref T` storage remains
stack-bounded; the conservative parameter model is the initial safety boundary.

The long-term model treats `ref T` as a stack-bounded reference, not as ownership. A
`ref` never extends the lifetime of the value it points at and is not a replacement for
`owned`, `shared`, or `weak`. Complex ownership, sharing, cycles, or escaping references
should use ARC objects instead.

Every `ref` carries an implicit lifetime rank tied to the stack frame or lexical storage
that created it. A reference may be used directly in that scope and may be passed into
deeper stack frames, but it must not escape to a shallower or longer-lived scope. In
particular:

- Returning a `ref` newly created from the current stack frame is forbidden.
- Returning a `ref` received from an older caller frame is allowed only if the returned
    reference does not outlive that older origin.
- Storing a `ref` into a global, static binding, heap-owned object, or longer-lived
    outer scope is forbidden unless the compiler can prove the storage lifetime is no
    longer than the referenced origin.
- A closure that captures a `ref` may be called inside the reference's valid scope, but
    the closure itself must not escape from the scope where the captured reference is
    valid. Returning such a closure or storing it into longer-lived storage is forbidden.
- Tuples, lists, dictionaries, structs, and closure values may contain refs; the lifetime
    of the aggregate is the most restrictive lifetime among the refs it contains. Informally,
    an aggregate containing refs is only as long-lived as its youngest reference.

This makes `ref` useful for local, performance-sensitive call chains while keeping the
default recommendation simple: use plain values for ordinary code and ARC references for
complex ownership.

### 7.7 Default parameter values

```
let connect = func (.host String, .port Int = 8080) -> Connection?IOError { ... }
connect(.host "localhost")           // uses default port
connect(.host "localhost", .port 443) // explicit port
```

### 7.8 Self-referential bindings

A binding may refer to itself by name if its type is annotated beforehand:

```
let fib : (.n Int) -> Int = func (.n Int) {
    if n <= 1 { n } else { fib(.n n - 1) + fib(.n n - 2) }
}
```

Same rule applies to closures:

```
let fib : (Int) -> Int = { n ->
    if n <= 1 { n } else { fib(n-1) + fib(n-2) }
}
```

### 7.9 Pipe operator `|>`

`|>` pipes the left-hand value into a function call. `_` is a placeholder marking where the value is injected:

```
x |> f(a, _, b)         // f(a, x, b)
x |> _.toString()       // x.toString()
xs |> filter { $0 > 0 } // filter(xs, { $0 > 0 })
```

`_` must appear exactly once per pipe expression.

**Parens are optional** when zero extra arguments are supplied beyond the piped value:

```
xs |> sort      // same as xs |> sort()
xs |> collect   // same as xs |> collect()
```

### 7.10 UFCS — Uniform Function Call Syntax

`x.f(args)` is always sugar for `f(x, args)`:

```
x.toString()         // toString(x)
xs.filter { ... }    // filter(xs, { ... })
p.length             // length(p) — UAP: no parens needed for zero-extra-arg methods
```

### 7.11 No overloading

Function overloading is not permitted. Functions sharing the same name must be declared in traits — dispatch happens through trait resolution.

### 7.12 Case closures

A case closure is a closure whose body is a pattern dispatch table:

```
let describe = {
    case Int i -> "integer: {i}"
    case String s -> "string: {s}"
    case _ -> "unknown"
}
```

Case closures are first-class values. They unify `match`, `catch`, and overloaded dispatch.

`match` is sugar for pipe + case closure:

```
match value {
    case Int i -> ...
    case String s -> ...
}
// desugars to:
value |> {
    case Int i -> ...
    case String s -> ...
}
```

---

## 8. Tuples and Lists

### 8.1 Parentheses are grouping

Parentheses never create structure — they group. Commas separate list elements:

```
1, 2, 3             // list of three Ints
(1, 2, 3)           // identical — parens are grouping
(1, (2, 3))         // identical — nested parens flatten
```

### 8.2 Named tuples

Named tuples are unordered records. Field order is irrelevant — two named tuples with the same fields in different order are identical:

```
(.x 42, .y "hello")       // named tuple
(.y "hello", .x 42)       // identical
```

Field access:

```
let t = (.x 42, .y "hello")
t.x    // 42
t.y    // "hello"
```

Nested:

```
let t = (.point (.x 1, .y 2), .label "hello")
t.point.x    // 1
```

The dot prefix is part of named tuple construction. `(x 42, y "hello")` is a
positional list whose elements are the applications `x 42` and `y "hello"`.

### 8.3 Positional lists

Positional (unnamed) lists are ordered. Elements are accessed by index:

```
let xs = 1, 2, 3     // *Int
xs.at(0)             // 1
xs.0                 // 1 — compile-time index
```

### 8.4 Named vs positional tuple types

| Form | Type syntax | Characteristics |
|---|---|---|
| Named tuple | `(.x Int, .y String)` | Unordered; field access by name |
| Positional list | `*Int` or `(Int, String, Bool)` | Ordered; access by index |
| Homogeneous list | `*T` | Variable-length; homogeneous |

### 8.5 Variadic pack `*T`

`*T` in a type expression means zero or more values of type `T`. At most one pack is allowed per type list, but it may appear at any position:

```
*Int                    // zero or more Ints
Int, *String, Bool      // one Int, any Strings, one Bool
*Int, String            // any Ints, one String
```

### 8.6 Auto-flattening

Lists are always flat. There are no nested lists. The only nesting boundary is a named tuple field or a struct:

```
f(xs)              // always f(x1, x2, ...) — xs is always spread
(a, (b, c))        // identical to a, b, c
```

To avoid flattening, wrap in a named field or struct:

```
(.inner (1, 2, 3), .outer 4)  // inner is a named field — not flattened
```

### 8.7 Unit type

`()` is the empty list — the unit type. It is the return type of functions that produce no value, and the empty tuple/list literal.

### 8.8 Pack broadcast `*(expr)`

Applies an operation elementwise over a pack, producing a new pack:

```
let xs : *Int = 1, 2, 3
*(xs + 1)           // *Int = 2, 3, 4
*(xs * xs)          // *Int = 1, 4, 9
*(points.x)         // *Float — extract field from each struct
*(xs + ys)          // elementwise — xs and ys must be same length
```

Inside `*(expr)`, the pack variable refers to a single element — iteration is implicit. Desugars to `map` + `collect` but is optimized at compile time for static packs.

### 8.9 Dictionaries

Dictionary literals use square brackets:

```
["abc" 42, "def" 123]   // [String Int]
[K V]                   // generic dictionary type
```

Dictionaries are unordered. Keys must implement `Hashable`. Dictionaries implement `Queryable`, yielding `(.key K, .value V)` named tuples.

### 8.10 Runtime collection values

Lists, named tuples, dictionaries, struct fields, and enum payload fields are value-semantics containers. Copying a value, passing it as an argument, or reading it from an environment is cheap and shares immutable storage. The first write to a shared container detaches it with copy-on-write, so later mutation through one binding does not alter earlier copies. Explicit language-level clone operations perform a bounded deep clone and are subject to the active collection and recursion budgets.

---

## 9. Structs

### 9.1 Struct declaration

A struct is a named template over a tuple type:

```
let Point2f = struct (.x Float, .y Float)
let User = struct (.name String, .age Int, .email String)
```

### 9.2 Instantiation

From a tuple literal:
```
let p = Point2f(.x 1.0, .y 0.0)
```

From an existing tuple binding:
```
let t = (.x 1.0, .y 0.0)
let p = Point2f t
```

### 9.3 Struct to tuple

Pattern matching (destructuring):
```
let (.x, .y) = p     // binds x and y from p's fields
```

Normalization operator `*`:
```
let t = *p           // yields (.x 1.0, .y 0.0) as plain tuple
```

### 9.4 Extensions

Methods and properties are added to structs via `extend` blocks:

```
extend Point2f {
    // method
    distanceTo(.self Point2f, .other Point2f) -> Float {
        let dx = self.x - other.x
        let dy = self.y - other.y
        (dx*dx + dy*dy).sqrt()
    }

    // read-only property
    magnitude {
        get { (x*x + y*y).sqrt() }
    }

    // read-write property
    label {
        get { self._label }
        set(.v String) { self._label = v }
    }
}
```

Property rules:
- `self` is implicitly available in property `get` and `set` bodies
- `set` is only valid on `mut` receivers
- Read-only properties have `get` only

### 9.5 Generic structs

```
let Pair = struct <forall T, forall U> (.first T, .second U)
let Box  = struct <forall T> (.value T)
```

---

## 10. Traits and Extensions

### 10.1 Trait declaration

Traits define interfaces over a generic type parameter:

```
trait <forall T> Equatable {
    equals(.self T, .other T) -> Bool
}

trait <forall T> Comparable {
    compare(.self T, .other T) -> Int   // negative, zero, positive
}

trait <forall T> Printable {
    print(.self T) -> ()
    format(.self T) -> String
}
```

### 10.2 Methods vs free functions in traits

Methods have an explicit `self` parameter. Free functions do not:

```
trait <forall T> Hashable {
    hash(.self T) -> Int          // method
    combine(.a T, .b T) -> T      // free function
}
```

### 10.3 Associated types

`associated` binds a type member to a concrete type expression derived from the trait's type parameter:

```
trait <forall Q> Queryable {
    associated T = Q.ElementType
    next(.self mut Q) -> T?Exhausted
}
```

Associated types must be concrete — no trait types in associated type expressions.

### 10.4 Implementing traits

Traits are implemented via `extend` blocks:

```
extend Point2f {
    // implements Equatable<Point2f>
    equals(.self Point2f, .other Point2f) -> Bool {
        self.x = other.x and self.y = other.y
    }
}
```

### 10.5 Constrained extensions

Extensions can be constrained to types satisfying a trait:

```
extend <any Queryable C> C {
    associated T = C.ElementType

    filter(.self C, .pred (T) -> Bool) -> Query(T) { ... }
    map(.self C, .f (T) -> U) -> Query(U) { ... }
    collect(.self C) -> *T { ... }
}
```

### 10.6 Trait qualification

When multiple traits define the same function name and a type implements both, the call is ambiguous and must be qualified:

```
Printable.format(x)    // explicit trait qualification
x.format()            // error if ambiguous — must qualify
```

### 10.7 Trait combinators

Traits form a boolean algebra:

| Combinator | Syntax | Meaning |
|---|---|---|
| Conjunction | `T1 & T2` | Must implement both |
| Disjunction | `T1 \| T2` | Must implement at least one |
| Complement | `~T` | Must NOT implement T |

```
<any (Container & Iterable) C>      // C must be both
<any (Readable | Writable) S>       // S must be at least one
<any (Numeric & ~Float) T>          // T is Numeric but not Float
```

Trait expressions are first-class values:

```
let ReadWrite = Readable & Writable
<any ReadWrite S> ...
```

When `T1 | T2` is used as a constraint, only methods in the intersection of both traits are available unless narrowed via pattern matching.

### 10.8 Trait declaration syntax in `extend`/`trait` blocks

Inside `extend` and `trait` blocks, a lighter declaration syntax is used:

**Method:**
```
methodName(.self T, .param1 Type1, .param2 Type2) -> ReturnType {
    // body
}
```

**Property:**
```
propertyName {
    get { /* body; self implicit */ }
    set(.v ValueType) { /* body; self implicit */ }
}
```

---

## 11. Generics

### 11.1 Every parameter needs an introducer

A generic parameter list is written in angle brackets. **Each parameter must carry
its own explicit introducer** — either `forall` (unconstrained) or `any Trait`
(constrained). A single `forall` or `any` may never be shared across several names,
because mixed lists are ambiguous to read:

```
<forall T, U, any Comparable V, W>                        // ❌ chaotic — which intro covers what?
<forall T, forall U, any Comparable V, any Comparable W>  // ✅ each parameter introduced
```

The two introducer forms are:

| Form | Meaning |
|---|---|
| `forall T` | Unconstrained universal — accepts any type |
| `any Trait T` | Constrained — `T` must implement `Trait` |

A trait is only usable *as a type* when preceded by `any` (here, and in `x is any
Trait`). The bare trait name appears only inside a trait expression
(`(Comparable & Printable)`) or as the right-hand side of a `where` test
(`T is Comparable`).

### 11.2 Universal quantification — `forall`

`forall` introduces one unconstrained type parameter:

```
let identity = func <forall T> (.x T) -> T { x }
let swap = func <forall T, forall U> (.pair (.first T, .second U)) -> (.first U, .second T) { ... }
```

### 11.3 Constrained generics — `any`

`any Trait T` introduces a type parameter constrained to implement `Trait` (the
`any` introducer is required). Inside the generic body, the full interface of
`Trait` is available on values of type `T`:

```
let max = func <any Comparable T> (.a T, .b T) -> T {
    if a.compare(b) > 0 { a } else { b }
}

let bothComparable = func <any Comparable V, any Comparable W> (.a V, .b W) -> Int { 0 }
```

### 11.4 Multi-constraint generics and `where`

Multiple traits on one parameter combine with `&`:

```
<any (Comparable & Hashable) T>
```

For constraints that span parameters or cannot be written as a single trait, add a
**single `where` clause after all the parameters have been introduced**:

```
<forall T, forall U where T is Comparable and U is Printable>
<forall T where T is Numeric and not T is Float>
<forall T, forall U where T != U>           // the two types must differ
```

`where` clauses are compile-time boolean expressions. Logical connectives are
`and`, `or`, `not`; constraints are `T is Trait` (trait/type test) and
`T = U` / `T != U` (type identity between two parameters). Only **one** `where`
clause is permitted per parameter list, and it always comes last.


### 11.5 Existential types

`any Trait` as a type annotation introduces an existential — the concrete type is erased behind the trait interface:

```
let x : any Comparable = 42        // existential
func (.x any Comparable) { ... }   // existential parameter
```

Trait annotations in parameter position are sugar for implicit constrained generics:

```
func (.x any Comparable) { ... }
// equivalent to:
func <any Comparable T> (.x T) { ... }
```

**Tuple field types must be concrete** — trait types are not allowed in tuple type declarations, even as `any`:

```
(.x Int, .y String)           // ✅ concrete
(.x T, .y U)                  // ✅ generic — resolved at instantiation
(.x any Comparable, .y Int)   // ❌ trait in tuple field — not allowed
```

### 11.6 `forall` vs `any` distinction

| Form | Meaning | Dispatch |
|---|---|---|
| `<forall T> ...` | Universal — works for all T | Monomorphized at call site |
| `<any Trait T> ...` | Existential — type erased | Dynamically dispatched |

### 11.7 Generic type annotations

```
<forall T> T -> T                              // identity function type
<forall T where T is Comparable> (T, T) -> T  // constrained
Pair<Int, String>                             // generic type instantiation
Pair<_, String>                               // infer one generic argument from context
```

Generic instantiation with value-call syntax is not valid: write `Pair<Int, String>` in type
contexts, not `Pair(Int, String)`.

---

## 12. Pattern Matching

### 12.1 Case closures

All pattern matching is done through case closures:

```
{
    case Pattern1 -> body1
    case Pattern2 -> body2
    case _ -> defaultBody
}
```

`match` is sugar:

```
match expr {
    case Pattern -> body
    ...
}
// desugars to:
expr |> { case Pattern -> body; ... }
```

### 12.2 Pattern kinds

**Wildcard:**
```
case _ -> ...          // matches anything, binds nothing
```

**Binding:**
```
case x -> ...          // matches anything, binds to x
```

**Value pattern** — matches a specific value:
```
case =0 -> ...
case ="hello" -> ...
case =MyConstant -> ...
```

**Type pattern** — matches any type compatible with T. Predicate types are allowed:
```
case : Int -> ...
case : any Comparable -> ...
```

**Strict type pattern** — matches exactly the named type, binds to name:
```
case Int i -> ...          // exactly Int, bound to i
case String s -> ...       // exactly String, bound to s
case Point2f p -> ...      // exactly Point2f, bound to p
```

**Nested type constraint** — constrains another pattern with a type test:
```
case x : Int -> ...                 // bind x if the value is Int
case (.x, .y) : Point -> ...        // destructure only if the value is Point
case (.x : Int, .y : Int) -> ...    // constrain individual fields
```

**Nested pattern** — `P%Q` matches both patterns against the same value and
introduces all bindings from both sides:
```
case p%(.x, .y) -> ...              // bind whole value as p, also bind x and y
case .x%(a, b) -> ...               // bind field x, then destructure that field
```

This is a general pattern combinator. It is not special to named tuples; named
tuple fields use it because `.x` already means “match and bind field x”.

**Named tuple pattern** — non-exhaustive, reorderable:
```
case (.x, .y) -> ...              // bind fields x and y
case (.x, .y =0) -> ...           // x bound, y must equal 0
case (.x%(a, b), .y) -> ...       // x field is also destructured as a list
case (.name) -> ...               // only match name field
```

**List pattern** — exhaustive; one pack allowed:
```
case (a, b, c) -> ...             // exactly three elements
case (head, *tail) -> ...         // first + rest
case (x, *xs, y) -> ...           // first, middle pack, last
case (*all) -> ...                // everything in pack
```

**Guard:**
```
case Int i where i > 0 -> ...
case (head, *tail) where tail.count > 3 -> ...
```

### 12.3 Pattern matching union types

Union variants are matched with strict type patterns:

```
let v : Int | String = ...
match v {
    case Int i -> "integer: {i}"
    case String s -> "string: {s}"
}
```

### 12.4 Pattern matching optionals

```
let x : Int? = ...
match x {
    case Int i -> "has value: {i}"
    case Nil _ -> "empty"
}
```

### 12.5 Pattern matching throwable types

```
let result : Int?IOError = ...
match result {
    case Int i -> "success: {i}"
    case IOError e -> "error: {e}"
}
```

---

## 13. Error Handling

### 13.1 `T?E` — throwable types

`T?E` is a distinct built-in type representing either a value of type `T` or an error of type `E`. It is not sugar for `T | E` — it has dedicated grammar and special semantics.

```
let divide = func (.a Int, .b Int) -> Int?DivisionError { ... }
let readFile = func (.path Path) -> String?IOError { ... }
```

### 13.2 `throw` — construct an error branch

`throw` constructs the error branch of a throwable expression and raises it through the current evaluation context. A thrown value can be an arbitrary expression, or it can be tagged with an explicit error type:

```
throw "oops"              // throws a String error value
throw IOError             // throws an IOError value with no payload
throw IOError message     // throws IOError carrying message
```

In `throw TypeName value` and `throw TypeName`, the leading identifier is treated as an explicit error type only when it follows the type-name convention: it starts with an uppercase ASCII letter. A lowercase identifier is an ordinary payload expression, so `throw message` throws the value named `message`, while `throw IOError` throws an `IOError` value with no payload.

Inside a function returning `T?E`, `throw E` is assignable to that return position. Outside a matching throwable context it behaves as a thrown error signal and must be handled by `try`, `try?`, `try!`, or `catch`.

### 13.3 `try` — propagate

`try` unwraps `T?E` to `T`, propagating the error upward if the result is an error. The enclosing function must return a compatible `?E` type:

```
let safeDivide = func (.a Int, .b Int) -> Float?MathError {
    let result = try divide(.a a, .b b)   // propagates DivisionError
    Float(result)
}
```

### 13.4 `try?` — convert to optional

Discards the error, yields `T?`:

```
let result : Int? = try? divide(10, 0)   // nil on error
```

### 13.5 `try!` — force unwrap

Crashes if the result is an error. Use only when failure is impossible:

```
let result = try! divide(10, 2)    // Int, crashes if error
```

### 13.6 `catch` — inline error handling

`catch` handles the error branch inline, yielding `T`:

```
let result = divide(10, 0) catch { 0 }                    // default on error
let result = divide(10, 0) catch { e -> log(e.message); 0 } // handle with error value
```

`catch` with pattern matching:

```
let result = riskyOp()
    catch IOError  { -1 }
    catch ParseError e { log(e); 0 }
    catch { -999 }      // catch-all
```

`catch` removes the handled error type from the union, narrowing the result type.

### 13.7 Error type composition

```
T?(IOError | ParseError)    // can fail with either
```

`try` widens the error type when multiple throwable calls are composed:

```
let f = func () -> Int?(IOError | ParseError) {
    let x = try readFile('data.txt')    // ?IOError
    let y = try parseInt(x)             // ?ParseError
    x.length + y
}
```

### 13.8 Error type inference

Error types are inferred from the function body when not annotated:

```
let f = func (.path Path) -> Int?_ {   // _ = inferred error type
    let s = try readFile(.path path)
    try parseInt(s)
}
```

---

## 14. Optionals

`T?` represents a value that may be absent. It is a distinct type from `T?E`.

```
let name : String? = findUser()?.name
let value = name ?? "anonymous"     // null coalescing
let upper = name?.toUpperCase()     // optional chaining
```

Pattern matching:

```
match name {
    case n where n is String -> n.toUpperCase()
    case : Nil -> "anonymous"
}
```

`guard let` for early exit:

```
guard let user = findUser(id) else { return throw NotFound }
```

---

## 15. Union Types

`T | U` is a plain built-in union — a value that is either `T` or `U`. Unlike `T?E`, unions have no special grammar beyond pattern matching.

```
let v : Int | String | Bool = ...

match v {
    case : Int -> ...
    case : String -> ...
    case : Bool -> ...
}
```

Union types are exhaustively matched — the compiler enforces that all variants are handled.

---

## 16. Concurrency

### 16.1 Language-level concurrency

Only three concurrency features are at the language level — all others are library:

| Feature | Level |
|---|---|
| `async T` type qualifier | Language |
| `await` expression | Language |
| Implicit `async` propagation | Language |

### 16.2 `async T` — pending values

`async T` is a type qualifier meaning "a value of type T that may not be available yet":

```
let fetchUser = func (.id Int) -> async User?NetworkError { ... }
```

No `async` modifier on the function — the return type expresses the asynchrony. The function returns immediately with an `async User?NetworkError`.

### 16.3 `await` — unwrapping pending values

`await` suspends the current execution until the value is ready:

```
let user = await fetchUser(.id 42)     // User?NetworkError
let name = try await fetchUser(.id 42) // User, propagates NetworkError
```

`await` can only appear in a context that itself returns `async T`.

### 16.4 Implicit async propagation

`async` flows through expressions automatically without annotation:

```
let pending = fetchUser(.id 42)     // async User?NetworkError
let name = pending?.name            // async String? — async propagates
```

### 16.5 Parallel execution via pack broadcast

Combining `*()` broadcast with `async` launches computations in parallel:

```
let ids : *Int = 1, 2, 3, 4, 5
let results = *(fetchUser(ids))    // *async User?NetworkError — all launched in parallel
let users = await results          // wait for all — parallel join
```

### 16.6 Concurrency library

All other concurrency utilities live in the standard library:

```
// Threads
let t = Thread.spawn { ... }
t.join()

// Channels
let ch = Channel(Int)
ch.send(42)
let x = await ch.receive()

// Tasks
let task = Task.spawn { fetchUser(.id 42) }
await task

// Coordination
awaitAny(task1, task2, task3)    // first to complete
awaitAll(task1, task2, task3)    // all complete
timeout(fetchUser(.id 42), 5.seconds)

// Synchronization
let m = Mutex(.value 42)
let guard = m.lock()
guard.value += 1
```

### 16.7 `Atomic(T)` — intrinsic library type

`Atomic(T)` is an intrinsic library struct — not a keyword. Its implementation is compiler-provided:

```
import Concurrency.Atomic

let counter : Atomic(Int) = Atomic(.value 0)
counter.increment()
counter.compareAndSwap(.expected 0, .new 1)
let v = counter.load()
```

---

## 17. Query System

### 17.1 Trait hierarchy

The collection trait hierarchy from most general to most specific:

```
Container               // has ElementType, count, isEmpty
  └── Iterable          // has next() -> T?Exhausted
        └── Queryable   // has filter, map, reduce, etc.
              └── Collection          // has at(), slice()
                    ├── MutableCollection    // has set(), append(), remove()
                    ├── OrderedCollection    // has sort(), first(), last()
                    └── Associative         // has KeyType, ValueType, get(), set()
```

### 17.2 `Queryable` trait

```
trait <forall Q> Queryable {
    associated T = Q.ElementType
    next(.self mut Q) -> T?Exhausted
}
```

### 17.3 Pipeline operations

All operations are defined via `extend <any Queryable C> C`:

```
filter(.self C, .pred (T) -> Bool) -> Query(T)
map(.self C, .f (T) -> U) -> Query(U)
flatMap(.self C, .f (T) -> Query(U)) -> Query(U)
reduce(.self C, .init A, .f (A, T) -> A) -> A
sort(.self C, .by (T, T) -> Bool) -> Query(T)
groupBy(.self C, .key (T) -> K) -> Query((.key K, .values Query(T)))
zip(.self C, .other Query(T)) -> Query((T, T))
take(.self C, .n Int) -> Query(T)
drop(.self C, .n Int) -> Query(T)
collect(.self C) -> *T
count(.self C) -> Int
first(.self C) -> T?Empty
last(.self C) -> T?Empty
forEach(.self C, .f (T) -> ()) -> ()
```

### 17.4 `Query(T)` — lazy pipeline wrapper

`Query(T)` is lazy — computations are deferred until a terminal operation is called.

**Terminal operations** (materialize the pipeline):
`collect()`, `count()`, `first()`, `last()`, `reduce()`, `forEach()`

**Non-terminal operations** return `Query(T)` — the pipeline grows lazily:
`filter()`, `map()`, `flatMap()`, `sort()`, `groupBy()`, `zip()`, `take()`, `drop()`

### 17.5 Pipeline syntax

```
let result =
    users
    |> filter { $0.age > 18 }
    |> map { $0.name }
    |> sort
    |> collect
```

### 17.6 `#query` DSL block

Comprehension syntax is provided by the standard library as a token-stream parser plugin named `query`. The core lexer does not reserve `from`, `select`, `order`, `join`, `on`, `into`, `take`, or `by`; they remain ordinary identifiers outside the `#query` plugin scope. Inside `#query`, the plugin interprets them as DSL-local syntax and emits ordinary AST built from pipeline operations:

```
let results = #query {:
    from x in users
    where x.age > 18
    select x.name
    order by x.name
:}

let joined = #query {:
    from x in users
    join d in departments on x.deptId = d.id
    where x.age > 18
    group by d.name into grp
    select (.dept d.name, .count grp.count())
    order by d.name
    take 10
:}
```

### 17.7 Ranges

```
1..10       // Int range, exclusive upper bound
1...10      // Int range, inclusive upper bound
1..         // infinite range — must be bounded by take()
```

Ranges are lazy `Queryable` — no list is materialized until consumed:

```
1..
|> filter { $0 % 2 = 0 }
|> map { $0 * $0 }
|> take 5
|> collect
// *Int = 4, 16, 36, 64, 100
```

### 17.8 Pack promotion

A `*T` pack auto-promotes to `Query(T)` in pipeline context:

```
let xs : *Int = 1, 2, 3
xs |> filter { $0 > 1 }   // *Int promotes to Query(Int)
```

---

## 18. Metaprogramming

### 18.1 Overview

The metaprogramming system has three complementary mechanisms:

| Mechanism | Syntax | Nature |
|---|---|---|
| Decorator | `@Name(args)` before a declaration | Active — defined by `macro`; transforms declarations |
| DSL block | `#Name {: :}` | Active — defined by `macro`; custom token stream handling |
| Scoped annotation | `Name[[args, content]]` | Passive — no definition; arbitrary metadata label |

Macro definitions are ordinary source code. Standard-library DSLs such as
`#query` and `#shell`, and decorators such as `@command`, are exported macros in
the standard library rather than privileged compiler syntax.

### 18.2 Compile-time bindings and macro bindings

Compile-time values and macros are separate declaration forms:

```
static let MaxRetries = 3
static let ConfigName = "debug"

export macro query = parseDsl(...)
macro logged = func (.decl DeclNode) -> *DeclNode { ... }
```

`static let` declares a compile-time value. Its initializer must be fully
resolved during compilation and may only depend on compile-time-visible values.
`static let` initializers cannot use AST reflection, `quote`, `splice`, `emit`,
`TokenStream`, or other macro-only facilities. If the resulting value is
runtime-reifiable, ordinary runtime code may use it:

```
static let MaxRetries = 3

let retry = func (.action () -> Bool) -> Bool {
    runAtMost(.count MaxRetries, .action action)
}
```

`macro` declares a macro binding in the macro namespace. A macro initializer must
also be compile-time-visible, but it may use macro-only facilities and must match
one of the supported macro protocols. Macro bindings are not runtime values and
cannot be referenced as ordinary expressions.

```
macro query = parseDsl(...)
macro command = decorator()

macro customDsl = func (.tokens TokenStream) -> ASTNode?ParseError {
    ...
}

macro logged = func (.decl DeclNode) -> *DeclNode {
    ...
}
```

The declarative constructors `parseDsl(...)` and `decorator(...)` are standard
library helpers for common macro shapes. Implementations may temporarily accept
the older compatibility spellings `parserDsl(...)`,
`static let name = parserDsl(...)`, or `static let name = decorator(...)`, but
the normative syntax is `macro name = ...`.

Metaprogramming expansion runs before type checking. Macro code receives
parse-level AST, token streams, source spans, and explicit annotations, but not
inferred type information.

### 18.3 Decorators

A decorator macro receives a `DeclNode` and returns `*DeclNode` (zero or more
replacement declarations), or it is declared with the `decorator(...)`
constructor:

```
macro logged = func (.decl DeclNode) -> *DeclNode {
    match decl {
        case LetDecl(n, FuncDecl(fd)) ->
            let newBody = quote {
                log("calling {splice(n)}")
                splice(fd.body)
            }
            (LetDecl(.name n, .value FuncDecl(
                .params fd.params,
                .returnType fd.returnType,
                .body newBody
            )),)
        case _ -> (decl,)
    }
}
```

Usage:
```
@logged
let myFunc = func (.x Int) -> Int { x * 2 }
```

Decorators operate on declarations. In v0 the most important decorated declaration forms are `let`, `trait`, and `extend`; other declaration forms may be added under the same model. `struct` is an expression, not a declaration, so decorating a struct definition means decorating the surrounding `let` declaration:

```
@serializable
let User = struct (.name String, .age Int)
```

**Parameterized decorators** are macro values that receive arguments and produce
a decorator instance:

```
macro deprecated = func (.message String) -> DecoratorMacro {
    decorator(.apply func (.decl DeclNode) -> *DeclNode {
        emitWarning("Deprecated: {self.message}")
        (decl,)
    })
}

@deprecated("use newFunc instead")
let oldFunc = func (.x Int) -> Int { ... }
```

**Stacked decorators** are applied bottom-up:

```
@serializable
@command
let myCmd = func (...) { ... }
// applied as: serializable(command(myCmd))
```

Decorator expansion runs after parser DSL expansion and before type checking.
Decorators cannot inspect inferred types; they may inspect syntax, explicit type
annotations, and scoped annotations. Decorator results are fed back into the
macro expansion worklist, so they may contain calls to macros that were already
visible when the current expansion round began. Decorator results must not define
new macros.

Decorator names may be qualified:

```
import CLI as C

@C.command
let grep = func (...) { ... }
```

### 18.4 DSL blocks

DSL blocks are user-extensible token-stream parser plugins. A plugin macro is
invoked by `#Name {: ... :}`; it receives the raw token stream inside the block
and returns an `ASTNode` built from ordinary ElysiaScript AST constructors. The
core lexer still uses only core token categories — plugin-local words such as
`from` or shell flags are ordinary identifiers/operators until a plugin
interprets them.

The `{: :}` delimiter is reserved for parser DSL blocks so the DSL content can contain ordinary `{ ... }` braces without forcing the outer block to terminate.

DSL blocks are allowed in any grammatical position where an AST node is expected. The surrounding context constrains the returned node category:

| Context | Required output |
|---|---|
| Expression position | `ExprNode` |
| Declaration position | `DeclNode` or `*DeclNode` |
| Type position | `TypeNode` |
| Pattern position | `PatternNode` |

The plugin return type remains `ASTNode?ParseError`. The compiler checks the returned node category at the call site. The standard reflection API provides predicates for category checks:

```
isExprNode(.node ASTNode) -> Bool
isDeclNode(.node ASTNode) -> Bool
isTypeNode(.node ASTNode) -> Bool
isPatternNode(.node ASTNode) -> Bool
```

Plugin definitions use macro declarations:

```
macro query = func (.tokens TokenStream) -> ASTNode?ParseError {
    // parse DSL-local words such as from/select/order
    // emit a pipeline AST using filter(), map(), sort(), collect(), ...
}

macro shell = func (.tokens TokenStream) -> ASTNode?ParseError {
    // parse command-like tokens
    // emit ordinary calls to ls(), grep(), runProcess(), ...
}
```

Common declarative parser plugins may use `parseDsl(...)`:

```
export macro query = parseDsl(...)
export macro shell = parseDsl(...)
```

Usage:

```
#query {:
    from x in users
    where x.age > 18
    select x.name
:}

#shell {:
    grep "error" log.txt --context 3
:}
```

The compiler invokes the plugin during macro expansion. The plugin may consume
tokens, build AST with quote/splice helpers, and return a replacement node. It
must not mutate surrounding source text directly; all output is explicit AST.
Plugin-local syntax should reuse existing lexical forms — identifiers, literals,
operators, delimiters, named tuples, closures, and blocks. If a DSL needs a new
lexical form, that form must be designed as a general language token first rather
than hidden inside one plugin.

A plugin is resolved in the macro namespace of the current lexical/module scope:

```
macro Name = func (.tokens TokenStream) -> ASTNode?ParseError {
    ...
}
```

Then `#Name {: ... :}` calls that parser plugin.

DSL names may be qualified:

```
import Queries as Q

#Q.query {:
    from x in users
    select x.name
:}
```

Standard-library DSLs are ordinary plugins:

```
#shell {:
    ls . --all --long
    grep "error" log.txt --context 3
:}
```

`TokenStream` API:
```
TokenStream {
    peek(.self TokenStream) -> Token?
    next(.self mut TokenStream) -> Token?Exhausted
    expect(.self mut TokenStream, .kind TokenKind) -> Token?ParseError
    match(.self mut TokenStream, .kind TokenKind) -> Token?
    checkpoint(.self TokenStream) -> TokenCheckpoint
    restore(.self mut TokenStream, .checkpoint TokenCheckpoint) -> ()
}

Token(.kind TokenKind, .text String, .span SourceSpan)

TokenKind =
    Identifier | IntLiteral | FloatLiteral | StringLiteral
  | PathLiteral | Operator | Punctuation | Keyword | EOF
```

`Token.text` preserves the original spelling. This is how parser plugins define DSL-local keywords without adding core lexer keywords: `from`, `select`, and `order` are `Identifier` tokens whose text is interpreted only by the `query` plugin.

Parser DSL expansion runs before decorator expansion. Macro expansion uses a
worklist: generated AST may contain calls to macros that were already visible at
the start of the current expansion round, and those calls are expanded
recursively. Generated AST must not define new macros. The compiler enforces an
implementation-defined expansion depth limit and reports diagnostics with the
macro expansion stack.

### 18.5 Scoped annotations

`Name[[args, content]]` attaches passive metadata to any grammatical unit. No definition is required — annotations are just labeled markers discoverable by the reflection system:

```
// Annotating a function parameter
let process = func (MyColor[[.x Int]], .scale Float) -> () { ... }

// Annotating a struct field
let User = struct (
    PrimaryKey[[.id Int]],
    MaxLength[[255, .name String]],
    .email String
)

// Annotating a type position
let x : Owned[[Int]] = ...

// Annotating a declaration
Deprecated[["use newFunc",
    let oldFunc = func (.x Int) -> Int { ... }
]]
```

The last item inside `[[]]` is the annotated unit. All preceding items are annotation arguments.

Decorators query annotations via the reflection API:

```
macro command = func (.decl DeclNode) -> *DeclNode {
    match decl {
        case LetDecl(n, FuncDecl(fd)) ->
            let flagParams = fd.params
                |> filter { p -> p.annotations |> any { a -> a.name = "Flag" } }
            // generate CLI handling for flagParams...
    }
}
```

### 18.6 Code generation — `quote`, `splice`, `emit`

**`quote { }`** captures code as an `ASTNode` without evaluating it:

```
let node : ASTNode = quote { x + 1 }   // ASTNode, x not looked up
```

**`splice(node)`** injects an `ASTNode` into surrounding `quote {}` code:

```
let original = quote { x * 2 }
let wrapped = quote {
    let result = splice(original)
    log(result)
    result
}
```

**`emit`** injects declarations into the current expansion output. It is a
macro-only statement/declaration form, not an ordinary expression:

```
macro addCache = func (.decl DeclNode) -> *DeclNode {
    match decl {
        case LetDecl(n, FuncDecl(fd)) ->
            let cacheDecl = quote {
                let splice(n)_cache : [splice(fd.params.first.typeAnnot) splice(fd.returnType)] = []
            }
            emit cacheDecl     // inject cache dict alongside the decorated declaration
            (decl,)            // return original unchanged
    }
}
```

`emit` has three forms:

```
emit                  // emit the current decorated declaration unchanged
emit ast              // emit a DeclNode or *DeclNode value
emit quote { ... }    // quote declarations and emit them
```

`emit` may appear only while executing a macro. A `static let` initializer cannot
contain `emit`, and runtime code cannot call it.

**Return vs `emit`:**

| Mechanism | Purpose |
|---|---|
| Return `*DeclNode` | Replace or modify the decorated declaration itself |
| `emit` | Add extra declarations alongside the original |

If a decorator macro returns `()` and emits no declarations, the decorated
declaration is removed. Macro authors should prefer returning or emitting the
original declaration explicitly when preserving it matters.

### 18.7 Hygiene

Names introduced inside `quote {}` are **automatically fresh** — each `quote` invocation gets a unique scope. Generated names do not accidentally capture or clash with user-defined names.

```
let node1 = quote { let result = 42; result }    // result#1 internally
let node2 = quote { let result = "hi"; result }  // result#2 internally — no clash
```

References captured from the macro definition site are hygienic definition-site
symbols. A public macro may expand to code that references private helpers from
its defining module without exporting those helpers into the caller's ordinary
scope:

```
module SQL

let lowerSql = func (...) { ... }

export macro sql = func (.tokens TokenStream) -> ASTNode?ParseError {
    quote { lowerSql(splice(parseSql(tokens))) }
}
```

After expansion, the `lowerSql` reference is resolved through the macro's
definition-site capability, not through the caller's imports.

**Unhygienic names** — backtick-escaped names inside `quote {}` are intentionally injected into the caller's scope:

```
macro injectLogger = func (.decl FuncDecl) -> *DeclNode {
    let newBody = quote {
        let `logger` = Logger.default    // `logger` visible to caller
        splice(decl.body)
    }
    // ...
}
```

Backticks in `quote {}` mean "escape hygiene." Outside `quote {}`, backticks escape reserved keywords as identifiers.

### 18.8 Runtime reflection — `@reflect`

By default, no runtime type metadata is retained. Types decorated with `@reflect` opt in:

```
@reflect
let User = struct (.name String, .age Int, .email String)
```

Runtime access via the `Reflect` standard library module:

```
import Reflect

let info = Reflect.of(someUser)         // TypeInfo?
let fields = info?.fields               // *FieldInfo?
let firstName = fields?.first?.name     // "name"
```

### 18.9 `intrinsic` keyword

`intrinsic` marks a declaration whose implementation is compiler-provided. The signature is visible to the type system; the body is absent:

```
intrinsic let Int   = struct (...)
intrinsic let Float = struct (...)
intrinsic let Bool  = struct (...)
intrinsic let Atomic = struct <forall T> (...)
```

`intrinsic` declarations may be used in `static` contexts and form the bridge between the library and compiler internals.

### 18.10 Macro visibility and imports

Macros follow the same module visibility modifiers as ordinary declarations, but
they live in the macro namespace:

```
module SQL

macro privateDsl = parseDsl(...)
internal macro packageDsl = parseDsl(...)
export macro sql = parseDsl(...)
```

Import forms mirror ordinary symbols:

```
import SQL.sql
import SQL as S

#sql {: select 1 :}
#S.sql {: select 1 :}
```

Imported macro names participate only in macro lookup for `@` and `#` forms.
They do not create ordinary runtime bindings. Ordinary values and macros may have
the same spelling because they are resolved in different namespaces, but an
unqualified macro import conflict is still a compile error.

### 18.11 Reflection type hierarchy

The core reflection types (standard library, expandable):

```
ASTNode = DeclNode | ExprNode | StmtNode | TypeNode | PatternNode

DeclNode =
        LetDecl(.name String, .typeAnnot TypeNode?, .value ExprNode, .annotations *AnnotationInfo)
    | FuncDecl(.name String?, .params *ParamInfo, .returnType TypeNode, .body ExprNode, .annotations *AnnotationInfo)
    | StructDecl(.name String, .fields *FieldInfo, .annotations *AnnotationInfo)
    | TraitDecl(.name String, .params *TypeParamInfo, .methods *FuncDecl, .associated *AssociatedTypeInfo, .annotations *AnnotationInfo)
    | ExtendDecl(.target TypeNode, .constraint TypeNode?, .methods *FuncDecl, .properties *PropDecl, .annotations *AnnotationInfo)
    | ModuleDecl(.name String, .exports *DeclNode)

ParamInfo(.name String?, .typeAnnot TypeNode, .default ExprNode?, .isRef Bool, .annotations *AnnotationInfo)
FieldInfo(.name String, .typeAnnot TypeNode, .annotations *AnnotationInfo)
AnnotationInfo(.name String, .args *ASTNode, .content ASTNode)

TypeNode =
        ConcreteType(.name String, .args *TypeNode)
    | GenericParam(.name String, .constraint TypeNode?)
    | UnionType(.left TypeNode, .right TypeNode)
    | AsyncType(.inner TypeNode)
    | ThrowType(.value TypeNode, .error TypeNode)
    | OptionalType(.inner TypeNode)
    | PackType(.inner TypeNode)
    | FuncType(.params *TypeNode, .ret TypeNode)
```

---

## 19. OS Integration

### 19.1 Paths

Path literals use single quotes. `/` is the path concatenation operator:

```
let p = '~/Documents'
let q = p / 'project' / 'main.ext'    // ~/Documents/project/main.ext
let r = '.' / 'src'                    // ./src
```

Reserved path literals:

| Literal | Meaning |
|---|---|
| `'~'` | Home directory |
| `'.'` | Current directory |
| `'..'` | Parent directory |

Paths are typed strings — they interconvert with `String`:

```
let s : String = '~/Documents'       // Path -> String
let p : Path   = s                   // String -> Path, validated
```

Path interpolation uses the same closure-generating interpolation as strings:

```
let name = "project"
let p : Path = '~/Documents/{name}'   // ~/Documents/project
```

### 19.2 Environment variables

`$NAME` yields `String?` — absent if the variable is unset:

```
let home   = $HOME                      // String?
let config = $XDG_CONFIG_HOME ?? '~/.config'   // fallback
```

### 19.3 `ProcessResult`

All OS commands return `ProcessResult?IOError`:

```
let ProcessResult = struct (
    .stdout  String,
    .stderr  String,
    .code    Int
)
```

### 19.4 Shell commands as library functions

Common shell commands are typed standard library functions:

```
ls(.path Path = '.') -> *Path?IOError
cd(.path Path) -> ()?IOError
cat(*paths Path) -> String?IOError
grep(.pattern String, .path Path) -> *String?IOError
mkdir(.path Path, .flag recursive) -> ()?IOError
```

### 19.5 `@command` decorator

The `@command` decorator (standard library) generates CLI-style argument handling. It recognizes `Flag[[.param Bool]]` scoped annotations:

```
@command
let grep = func (
    .pattern         String,
    .path            Path,
    Flag[[.ignoreCase Bool]],
    Flag[[.recursive  Bool]],
    .context         Int = 0
) -> ProcessResult?IOError { ... }
```

### 19.6 `#shell` DSL block

`#shell` (standard library DSL) provides bash-style invocation syntax:

```
#shell {:
    ls . --all --long
    grep "error" log.txt --ignore-case --context 3
    cat file1.txt file2.txt
:}
```

Inside `#shell`, `--flag` and `-f` syntax is desugared to named function parameters.

---

## 20. Modules

### 20.1 Module declaration

A module declaration appears at the top of a file, exactly once:

```
module MyApp.Utils.StringHelpers
```

### 20.2 Visibility

| Modifier | Visibility |
|---|---|
| (default) | Module-private — not accessible outside the module |
| `internal` | Package-visible — accessible within the same package |
| `export` | Public — accessible outside the package |

```
export let myFunc = func (.x Int) -> Int { x * 2 }
internal let helperFunc = func (.x Int) -> Int { ... }
let privateImpl = func (.x Int) -> Int { ... }   // module-private

export macro query = parseDsl(...)
internal macro packageQuery = parseDsl(...)
macro localQuery = parseDsl(...)                 // module-private macro
```

The same visibility modifiers apply to macro declarations. Macro declarations
are imported through the same import forms, but they enter the macro namespace
and are used by `@` decorators and `#` DSL blocks rather than ordinary runtime
expressions.

### 20.3 Import statements

Imports are **scoped** — they may appear at any scope level and affect only that scope:

```
module MyApp.Core

import MyApp.Utils.StringHelpers         // file-level — available everywhere in file

let process = func (.x String) -> String {
    import MyApp.Crypto.Hash             // function-level — only inside this function
    hash(x)
}
```

Import forms:

```
import MyApp.Utils.StringHelpers              // import module
import MyApp.Utils.StringHelpers.trim         // import specific symbol
import MyApp.Utils.*                          // wildcard — all exported symbols
import MyApp.Utils.StringHelpers as Strings   // module alias
import MyApp.Utils.trim as trimStr            // symbol alias
```

Import conflicts are always compile errors — resolve with aliases:

```
import LibA.format              // brings `format` into scope
import LibB.format as fmtB      // alias to avoid conflict
```

### 20.4 Packages

A directory with a `package.lang` manifest file is a package. Packages are the unit of distribution and versioning.

The manifest may be empty, which creates an anonymous package boundary. A non-empty manifest declares package metadata with one field per line:

```
package MyApp
version "0.1.0"
```

`package` is required for non-empty manifests and uses a dot-qualified identifier. `version` is optional. `//` comments and blank lines are ignored. Unknown fields, duplicate fields, invalid package names, and manifests that declare `version` without `package` are compile-time/runtime import errors.

Package visibility is root-based: `internal` declarations are visible only to imports from files under the same `package.lang` root. Package names and versions are metadata for distribution and diagnostics; they do not make two different roots the same package.

---

## 21. Standard Library Overview

The standard library is organized into modules. All library features are built using the language's own type system, generics, traits, and metaprogramming — no privileged compiler magic except `intrinsic` declarations.

### Core types

| Module | Contents |
|---|---|
| `Core` | `Int`, `Float`, `Bool`, `String`, `Char` (all `intrinsic`) |
| `Core.Optional` | `Nil`, optional operations |
| `Core.Path` | `Path` type, path operations |
| `Core.Range` | `Range(T)`, range operations |

### Collections

| Module | Contents |
|---|---|
| `Collections` | `Container`, `Iterable`, `Queryable`, `Collection` traits |
| `Collections.List` | `*T` pack operations |
| `Collections.Dict` | `[K V]` dictionary operations |
| `Collections.Query` | `Query(T)`, lazy pipeline |

### Concurrency

| Module | Contents |
|---|---|
| `Concurrency` | `Thread`, `Task`, `Coroutine` |
| `Concurrency.Sync` | `Mutex`, `RwLock`, `Semaphore`, `Channel`, `Barrier` |
| `Concurrency.Atomic` | `Atomic(T)` — `intrinsic` |

### OS

| Module | Contents |
|---|---|
| `OS` | `ProcessResult`, `ls`, `cd`, `cat`, `grep`, `mkdir`, etc. |
| `OS.Env` | Environment variable utilities |
| `OS.Shell` | `#shell` DSL handler, `@command` decorator |

### Metaprogramming

| Module | Contents |
|---|---|
| `Reflect` | `Reflect.of()`, `TypeInfo`, `FieldInfo` |
| `Meta` | `ASTNode`, `DeclNode`, `TypeNode`, `TokenStream` |
| `Meta.Quote` | `quote`, `splice`, macro-only `emit` |

### Serialization

| Module | Contents |
|---|---|
| `Serialization` | `@serializable` decorator, `Serializable` trait |
| `Serialization.JSON` | JSON encode/decode |

### Numerics

| Module | Contents |
|---|---|
| `Numerics` | `Numeric`, `Comparable`, `Equatable` traits |
| `Numerics.Math` | `sqrt`, `pow`, `sin`, `cos`, etc. |

---

## Appendix A — Quick Reference

### Type qualifier summary

```
T?           // optional
T?E          // throwable
async T      // pending
mut T        // mutable
*T           // pack (zero or more)
owned T      // uniquely owned
shared T     // reference counted
weak T       // non-owning observer
T | U        // union
T & U        // intersection (trait algebra only)
~T           // complement (trait algebra only)
```

### Expression summary

```
let x = expr                     // binding
let x : T = expr                 // annotated binding
let x : mut T = expr             // mutable binding
static let x = expr              // compile-time value binding
lazy { expr }                    // explicit thunk

func (.x T) -> R { body }        // func expression with named parameter
{ params -> body }               // closure expression
{ case P -> body ... }           // case closure

x |> f(a, _, b)                  // pipe with placeholder
x.f(args)                        // UFCS method call
*(xs + 1)                        // pack broadcast

try expr                         // propagate error
try? expr                        // convert to optional
try! expr                        // force unwrap
throw expr                       // raise a throwable error branch
await expr                       // unwrap pending value
expr catch { handler }           // inline error handling

match expr { case P -> body }    // pattern match
guard cond else { exit }         // guard expression

#query {: from ... :}            // query comprehension DSL
#shell {: cmd ... :}             // shell DSL
macro query = parseDsl(...)      // parser DSL macro definition
export macro command = decorator() // public decorator macro definition
```

### Pattern summary

```
_                    // wildcard
x                    // binding
=expr                // value match
: T                  // non-strict type match
TypeName x           // strict type match
P%Q                  // both patterns match the same value
(.field)             // named tuple field
(a, *rest, b)        // list with pack
case P where expr    // guarded pattern
```

### Generic parameter summary

```
<forall T>                          // unconstrained
<any Trait T>                       // trait-constrained
<any (T1 & T2) C>                   // multi-constrained
<forall T where T is A and T is B>  // explicit constraint expression
```