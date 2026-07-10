# ElysiaScript Type System

> **Document scope:** This document is the authoritative reference for the ElysiaScript type
> system. It covers the type language, qualifiers, operators, concrete vs predicate types,
> generics, and type instantiation. For parser-level syntax, see [GRAMMAR.md](GRAMMAR.md);
> for the standard library collection trait hierarchy, see [LANGUAGE.md](LANGUAGE.md#17-query-system).

---

## Table of Contents

1. [Two Roles of Types](#1-two-roles-of-types)
2. [Concrete Types](#2-concrete-types)
3. [Predicate Types](#3-predicate-types)
4. [Type Qualifiers](#4-type-qualifiers)
5. [Type Operators](#5-type-operators)
6. [Trait Algebra](#6-trait-algebra)
7. [Function Types](#7-function-types)
8. [Generics](#8-generics)
9. [Type Aliases and Explicit Instantiation](#9-type-aliases-and-explicit-instantiation)
10. [Type Inference and `_`](#10-type-inference-and-)
11. [The Type Hierarchy](#11-the-type-hierarchy)
12. [Quick Reference](#12-quick-reference)

---

## 1. Two Roles of Types

A type expression in ElysiaScript plays one of two distinct roles depending on where it appears.
These roles are not two different syntaxes — they are two different **interpretations** of the
same type language. Understanding this distinction is the key to the type system.

---

### 1.1 Concrete types — storage positions

A **concrete type** describes the exact structure of a stored value. It must be fully resolved
at compile time: the compiler must know the size, layout, and fields of every value whose type
appears in a storage position.

**Storage positions** are:

| Position | Example |
|---|---|
| Tuple / named-tuple field type | `(.x Int, .y Float)` |
| Struct field type | `struct (.name String, .age Int)` |
| Generic type parameter binding | `T` once instantiated to a concrete type |

The rule is: **no trait types, no existential quantifiers, no unresolved wildcards in storage
positions.** The type must denote a single, fully-known kind of value.

```
// ✅ Concrete — all fields have fully-known types
let Point = struct (.x Float, .y Float)
let Pair  = struct <forall T, forall U> (.first T, .second U)  // T, U are concrete at instantiation

// ❌ Not concrete — Comparable is a predicate, not a structure
let Box = struct (.value any Comparable)   // error: trait type in struct field

// ❌ Not concrete — some carries a type-erased wrapper which is dynamically resolved
let Bag = struct (.item some Printable)     // not an error though
```

The motivation is that all collections, structs, and tuples in ElysiaScript are flat value
types. A trait like `Comparable` is not a single type — it is a predicate that many types
satisfy. A struct field must have a single concrete type; a "field that holds anything
Comparable" would require either a generic parameter (resolved at instantiation) or a
heap-allocated `some` reference, both of which are explicit.

---

### 1.2 Predicate types — annotation positions

A **predicate type** describes a **constraint** on an unknown type. It is analogous to a
concept or constrained type in C++20 (`Sortable auto x = ...`). Predicate types appear wherever
the compiler performs type inference and checking, not storage.

**Annotation positions** are:

| Position | Example |
|---|---|
| `let` binding annotation | `let x : any Comparable = ...` |
| Function parameter annotation | `func f(.x any Printable)` |
| Function return type | `func f() -> any Equatable` |
| Pattern type test | `case : any Comparable ->` |
| Generic `where` clause | `where T is Comparable and T is Hashable` |

In an annotation position, the type may be:
- A concrete type (as a restriction — only this exact type is accepted)
- A trait (`any Comparable`) — any type satisfying the trait
- A trait combinator (`any (Comparable & Hashable)`)
- An existential (`some Printable`) — heap-dispatched
- A wildcard (`_`) — inferred by the compiler

```
// Annotation position — predicate types are allowed
let x : any Comparable  = 42            // x must be Comparable; concrete type inferred as Int
let f = func (.x any Printable) {}      // x is any type that is Printable
let y : _ = "hello"                     // type fully inferred — _ means "figure it out"

// Pattern position — predicate type in type test
match value {
    case : any Comparable -> ...    // matches if value implements Comparable
    case : Int -> ...               // matches if value is exactly Int
    case x : Int -> ...             // matches Int and binds x
}
```

The key point: predicate types **never appear at rest in memory**. They are erased or
monomorphized at compile time. The compiler uses them to check and infer types but never
generates code that stores "a Comparable value" — it always resolves to a concrete type or
a `some` (heap-allocated) reference.

---

### 1.3 Dynamic types

A **dynamic type** describes a closed set of possible structures of a stored value. It's
basically the "materialization" of type disjunction (via type algebra). Dynamic types are
similar to concrete types that they can be used in both storage positions and annotation
positions; however, the *underlying* concrete type of a dynamic object cannot be resolved
at compile time.

```
let x : Int | String = 42           // x is annotated as "either Int or String"
let f = func (.x Int | String) {}   // x as a parameter also marked as dynamic
let E = enum {
    A
    B (.x Int)
}

match value {
    case A -> ...                   // matches if the underlying type is A
    case B (.x) -> ...              // matches if the underlying type is B
}
```

---

### 1.3 Summary of the distinction

| | Concrete type | Predicate type |
|---|---|---|
| **Where** | Storage: struct/tuple fields | Annotation: `let`, params, return, pattern |
| **What** | A single fully-known type | A constraint on an unknown type |
| **Examples** | `Int`, `String`, `*Float`, `Pair<Int, Bool>` | `any Comparable`, `some Printable`, `_` |
| **Trait types** | ❌ not allowed | ✅ allowed |
| **Wildcards** | ❌ not allowed | ✅ allowed |
| **Generic params** | ✅ allowed (resolved at instantiation) | ✅ allowed |

---

## 2. Concrete Types

### 2.1 Primitive types

All primitive types are `intrinsic` library structs — they have normal signatures visible to
the type system but their implementations are compiler-provided:

```
Int      — 64-bit signed integer
Float    — 64-bit IEEE 754 double
Bool     — true or false
String   — UTF-8 string
Char     — Unicode scalar value
Path     — validated filesystem path (subset of String)
```

These are fully concrete and may appear in any position.

---

### 2.2 Tuple and named-tuple types

A **positional tuple** type is an ordered sequence of concrete types. It is written as a
parenthesised comma-separated list:

```
(Int, String, Bool)        // 3-element positional tuple
(Float, Float)             // 2-element; equivalent to a 2D point without names
()                         // unit type — empty tuple, the return type of () -> ()
```

A **named tuple** type assigns names to fields. Field order is irrelevant — two named tuple
types with the same fields in different order are identical:

```
(.x Float, .y Float)       // named 2D point
(.name String, .age Int)   // named record
(.y Float, .x Float)       // identical to (.x Float, .y Float)
```

**Tuple type rules:**
- All field types must be concrete
- Field names must be unique within the tuple
- Named and positional elements may not be mixed in one tuple type
- `()` is the unit type — also the type of functions returning no value

---

### 2.3 Pack type `*T`

`*T` is a homogeneous ordered sequence of zero or more values of type `T`. It is the type of
variadic packs, lists, and function rest parameters:

```
*Int           // zero or more Ints
*String        // zero or more Strings
*(.x Float, .y Float) // zero or more named-tuple values — T is itself a named tuple
```

At most one `*T` may appear in a tuple type, but it may be at any position:

```
(Int, *String, Bool)   // one Int, any number of Strings, one Bool
(*Int, String)         // any number of Ints, one String
```

`*T` in a type is always concrete as long as `T` is concrete.

---

### 2.4 Dictionary type `[K V]`

A dictionary maps keys of type `K` to values of type `V`. Both must be concrete:

```
[String Int]           // maps String keys to Int values
[Int *Float]           // maps Int keys to lists of Floats
```

`K` must implement `Hashable` — this is a compile-time constraint checked when the dictionary
type is used, not encoded in the type syntax itself.

---

### 2.5 Struct types

A struct type is a named concrete type declared with `struct`:

```
let Point2f = struct (.x Float, .y Float)
let User    = struct (.name String, .age Int, .email String)
```

The struct name is the type. `Point2f` and `(.x Float, .y Float)` are **not** interchangeable —
a struct is a distinct named type, not a transparent alias for its field tuple. However, a
struct value can always be destructured into its underlying named tuple via pattern matching.

---

## 3. Predicate Types

### 3.1 Constrained types — `any Trait`

`any Trait` is an **existential type constraint**. It means "some type that implements Trait,
to be resolved at the use site." In annotation positions it enables constrained generics; the
compiler infers the concrete type from context and checks the constraint.

```
let x : any Comparable = 42          // x is an Int (inferred), which satisfies Comparable

let max = func <any Comparable T> (.a T, .b T) -> T {
    if a.compare(b) > 0 { a } else { b }
}
```

When `any Trait` appears in a function **parameter annotation** without an explicit generic
parameter list, it is sugar for an implicit generic parameter:

```
// These two are equivalent:
let f = func (.x any Printable) -> ()  { x.print() }
let f = func <any Printable T> (.x T) -> () { x.print() }
```

---

### 3.2 Dynamic dispatch — `some Trait`

`some Trait` is a **heap-allocated dynamically-dispatched reference** to some value that
implements `Trait`. Unlike `any Trait` (which is erased at compile time via monomorphization),
`some Trait` retains a vtable at runtime and involves an allocation.

```
let items : *some Printable = ...    // a list of heterogeneous Printable values
items |> forEach { $0.print() }    // dynamic dispatch at each call
```

`some Trait` **may not** appear in struct or tuple fields directly — it must be wrapped in
`owned`, `shared`, or `weak` since it involves heap allocation:

```
// ❌ — some in struct field without ownership qualifier
let Box = struct (.value some Printable)

// ✅ — owned heap reference to a some value
let Box = struct (.value owned some Printable)
```

---

### 3.3 `forall T` — universally quantified types

`forall T` in a generic parameter list introduces a universally quantified type parameter —
"for all types T, the following holds." It is valid only in declaration headers, not as a
standalone type expression:

```
// ✅ — forall in declaration header
let identity = func <forall T> (.x T) -> T { x }
let Pair = struct <forall T, forall U> (.first T, .second U)

// ❌ — forall is not a standalone type expression
let x : forall T. T  // error
```

Once in scope, `T` from `forall T` is a concrete (but unknown) type — it may appear in storage
positions within the declaration:

```
let Pair = struct <forall T, forall U> (.first T, .second U)
//                                       ^^^^^ T is concrete at instantiation — valid in struct field
```

---

## 4. Type Qualifiers

Type qualifiers are prefix or postfix modifiers that compose with any base type. They affect
the semantics of values without changing the underlying data layout.

### 4.1 Mutability — `mut`

`mut T` marks a value as mutable. Mutability is a property of the **binding**, not the type,
but it is expressed as a type qualifier for depth-independence — each level of a nested type
can be independently mutable or immutable.

```
let x : mut Int = 5
x = 6                            // ✅ — x is mut

let xs : mut *Int = 1, 2, 3      // mutable list structure; elements are immutable
let ys : *mut Int = 1, 2, 3      // immutable structure; elements are mutable
let zs : mut *mut Int = 1, 2, 3  // both structure and elements are mutable
xs.0 = 9                         // valid — index assignment is rooted in mut xs
```

`mut` is valid at any type level and in any position — annotation or storage:

```
let p : mut Point2f = Point2f(.x 1.0, .y 2.0) // mutable struct binding
let ps : *mut Point2f = ...                    // pack of mutable structs
let m : [String mut Int] = ...                 // dictionary with mutable values
```

Within a struct or tuple type, `mut` on a field means elements of that field are individually
mutable when the containing binding is mutable:

```
let Record = struct (
    .name    String,       // immutable field
    .counter mut Int       // mutable field
)
```

Default (no qualifier): **immutable**. There is no `let` vs `var` — mutability is always
explicit via the `mut` qualifier.

---

### 4.2 Optional — `T?`

`T?` is the optional type — either a value of type `T`, or `nil` (absent). It is syntactic
sugar for `T | Nil`.

```
let name   : String? = findUser()?.name   // may be nil
let result : Int?    = lookup(key)        // may be nil
```

Chained optionals:
```
let city : String? = user?.address?.city  // nil if any step is nil
```

Null coalescing — provide a default for the nil case:
```
let label = name ?? "anonymous"           // String
```

`T?` may be used in any type position. In a struct field it means the field may be absent:
```
let User = struct (.name String, .bio String?) // bio is optional
```

---

### 4.3 Throwable — `T?E`

`T?E` is a distinct type representing either a successful value of type `T` or an error of
type `E`. It is **not** the same as `T | E` — it carries dedicated language support for
propagation.

```
let readFile  : (Path) -> String?IOError
let parseInt  : (String) -> Int?ParseError
let safeDiv   : (Int, Int) -> Int?DivisionError
```

`T?E` and `T?` are related but distinct:
- `T?` = `T | Nil` — absence
- `T?E` = success `T` or typed failure `E` — explicit error

Composing error types — multiple throwable calls widen the error union:
```
let process = func (.path Path) -> Int?(IOError | ParseError) {
    let s = try readFile(path)   // ?IOError
    try parseInt(s)              // ?ParseError
}
```

The error type may itself be inferred:
```
let f = func (.path Path) -> Int?_ {   // _ = inferred error union
    let s = try readFile(path)
    try parseInt(s)
}
```

`T?E` may appear in any type position.

---

### 4.4 Async — `async T`

`async T` is the pending-value qualifier — "a value of type `T` that may not yet be
available." It is analogous to a typed future or promise, but built directly into the type
system as a qualifier rather than a library type.

```
let fetchUser : (Int) -> async User?NetworkError
let loadPage  : (URL) -> async String?IOError
```

`async` is always the **outermost** qualifier when composed:
```
async T?E     // pending value that may fail — async (T?E)
async T?      // pending value that may be absent
*async T      // pack of independent pending values — parallel-capable
```

Awaiting resolves the pending value:
```
let user = await fetchUser(42)    // User?NetworkError
```

`async` propagates implicitly through expressions without `await`:
```
let pending = fetchUser(42)         // async User?NetworkError
let name    = pending?.name         // async String? — async propagates
```

---

### 4.5 Ownership qualifiers — `owned`, `shared`, `weak`

These qualifiers describe **how a value is referenced on the heap**. They are analogous to
`unique_ptr`, `shared_ptr`, and `weak_ptr` in C++ but expressed as type qualifiers.

| Qualifier | Meaning | Lifetime |
|---|---|---|
| `owned T` | Unique ownership of heap-allocated T | Released when binding goes out of scope |
| `shared T` | Reference-counted shared ownership | Released when last reference drops |
| `weak T` | Non-owning observer of a `shared T` | Does not extend lifetime; access yields `T?` |

```
let a : owned  MyStruct = MyStruct(...)  // unique owner
let b : shared MyStruct = a              // share ownership; refcount = 2
let c : weak   MyStruct = b              // non-owning observer

let val : MyStruct? = c.value            // weak access — nil if already released
```

Ownership qualifiers in struct fields:
```
let Node = struct (
    .value    Int,
    .next     shared Node?,    // shared reference to next node
    .parent   weak   Node?     // back-reference; does not form a cycle
)
```

`owned` is the default for heap-allocated values (closures, `some` types, large structs passed
by reference). Plain value types (`Int`, `Float`, small structs) are copied — ownership
qualifiers on them are permitted but have no runtime effect; the compiler may warn.

`weak T` when dereferenced always yields `T?` — the access is explicitly fallible because the
original `shared T` may have been released.

`ref` is separate from `owned` / `shared` / `weak`. It is written as a type modifier,
for example `x : ref Int`, `func (.x ref T)`, `func (.x ref mut T)`, or `(.x ref T)`.
In the current conservative implementation, plain `ref T` parameters are read-only
borrows: the caller writes `ref expr`, but the referenced storage does not need to be
mutable and the callee may not assign through the parameter. Writable parameters are
written `ref mut T`; those require the caller to pass a mutable lvalue with `ref`, and
assignments in the callee write back through the reference. Mutable lvalues include
bindings and field/index chains rooted in mutable bindings. The intended type-system
model is a stack-bounded non-owning reference.

#### Future `ref T` lifetime model

`ref T` is a borrowed reference to storage owned elsewhere. It exists to pass large or
mutable objects efficiently through nearby stack frames, not to model long-lived
ownership. A `ref T` value carries an implicit origin lifetime:

- `local`: a reference created from storage in the current stack frame.
- `borrowed`: a reference received from a caller or enclosing scope.
- aggregate: a tuple/list/dict/struct/closure containing refs; its lifetime is the
    youngest, most restrictive lifetime among the refs it contains.

The core rule is: a value containing a `ref` may only be used or passed to the same or
deeper stack frames. It may not be returned, captured, stored, or otherwise moved into a
scope that can outlive the referenced storage.

Consequences:

- A function must not return a `ref` newly created from one of its own locals.
- A function may return a `ref` parameter only when the returned lifetime is known to be
    derived from a caller-origin reference and does not outlive that origin.
- A closure that captures a `ref` is lifetime-bounded by that captured ref. Such a
    closure may be called locally but must not be returned or stored into longer-lived
    storage unless the compiler proves the closure cannot outlive the ref origin.
- Structs, tuples, lists, and dictionaries that contain refs inherit the youngest ref
    lifetime. Storing such an aggregate into longer-lived storage is rejected.
- `mut ref T` and `ref mut T` remain distinct when first-class refs are added:
    `mut ref T` means a mutable binding whose value is a read-only reference, while
    `ref mut T` means a reference through which the referenced value may be assigned.
    `mut` controls assignment capability; `ref` controls aliasing and lifetime.

For complex ownership, shared mutable state, cycles, or values that must escape their
creating stack frame, the language recommends ARC objects (`owned`, `shared`, `weak`)
instead of `ref`.

---

### 4.6 Qualifier composition

All qualifiers compose. The precedence from outermost to innermost follows declaration order:

```
async mut owned T?E

// reads as:
// async ( mut ( owned ( T?E ) ) )
// = pending, mutable, uniquely-owned, throwable T
```

Practical combinations:

```
async String?IOError        // pending string, may fail with IOError
mut *Int                    // mutable pack of Ints
*mut Int                    // pack of mutable Ints
owned some Printable         // uniquely-owned heap value, dynamically dispatched
shared Node?                // shared optional reference to a Node
async *User?NetworkError    // pending pack of users, each may fail
```

---

## 5. Type Operators

Type operators combine types to produce new types. They operate at the type level, not the
value level.

### 5.1 Union — `T | U`

`T | U` is the sum type — a value that is either of type `T` or of type `U`.

```
Int | String         // either an Int or a String
Int | String | Bool  // three-way union
```

`T?` is exactly `T | Nil`. This is not a definition — `T?` is a built-in type that **equals**
`T | Nil` in the type algebra.

Union types are pattern-matched exhaustively:
```
let v : Int | String = ...
match v {
    case Int i    -> ...   // must handle Int
    case String s -> ...   // must handle String
    // compiler error if either case is missing
}
```

Union types in storage positions: allowed, as long as both `T` and `U` are concrete.

```
let Cell = struct (.value Int | String | Bool)  // ✅ concrete union in struct field
```

---

### 5.2 Intersection (trait algebra) — `T & U`

`T & U` as a **trait expression** means "any type that implements both T and U." This is used
in generic constraints and annotation positions only — it is not a value-level type operator.

```
// Annotation — x must implement both Comparable and Hashable
let x : any (Comparable & Hashable) = ...

// Generic parameter — T must be both
let f = func <any (Comparable & Hashable) T> (.x T) -> T { ... }
```

`T & U` is **not** valid in storage positions — it is purely a predicate:
```
let Box = struct (.value any (Comparable & Hashable))  // ❌ error: predicate in storage
```

---

### 5.3 Complement (trait algebra) — `~T`

`~T` as a **trait expression** means "any type that does NOT implement T." Used in constraints:

```
<any (Numeric & ~Float) T>       // T is Numeric but not Float
<any (Container & ~MutableCollection) C>   // read-only containers only
```

Like `&`, `~` is valid only in predicate positions.

---

### 5.4 Operator precedence in type expressions

From lowest to highest binding:

| Level | Operator | Associativity | Meaning |
|---|---|---|---|
| 1 | `async` | Prefix | Pending-value qualifier (outermost) |
| 2 | `?E` / `?` | Postfix | Throwable / optional |
| 3 | `\|` | Left | Union type |
| 4 | `&` | Left | Trait intersection (predicate only) |
| 5 | `~` | Prefix | Trait complement (predicate only) |
| 6 | `*` | Prefix | Pack type |
| 7 | `owned` `shared` `weak` `mut` | Prefix | Ownership / mutability qualifiers |
| 8 | `T?` | Postfix | Optional (sugar — same as level 2 but written postfix) |
| — | `( )` | — | Grouping |

```
async Int | String?IOError
// parsed as: async (Int | (String?IOError))

async (Int | String)?IOError
// pending (Int | String), may fail with IOError

*owned some Printable
// pack of uniquely-owned some-Printable values

mut *owned T?E
// mutable pack of uniquely-owned throwable T values
```

---

## 6. Trait Algebra

Traits form a **boolean algebra** — they are first-class values that can be combined with
`&`, `|`, `~` to produce new trait expressions. Trait expressions are used exclusively in
predicate positions (constraints, annotations, `where` clauses).

### 6.1 Conjunction `T1 & T2`

A type satisfies `T1 & T2` if and only if it satisfies both `T1` and `T2`.

In a constrained scope, only methods present in **both** traits are available without
qualification:

```
let process = func <any (Readable & Writable) S> (s S) -> () {
    s.read()    // ✅ — Readable method
    s.write()   // ✅ — Writable method
}
```

---

### 6.2 Disjunction `T1 | T2`

A type satisfies `T1 | T2` if it satisfies at least one of them.

In a constrained scope, only methods in the **intersection** of both traits' interfaces are
available without narrowing. To use methods specific to one trait, narrow with a type test:

```
let process = func <any (Readable | Writable) S> (s S) -> () {
    // Only methods common to both traits are available here
    match s {
        case : any Readable -> s.read()    // narrowed
        case : any Writable -> s.write()   // narrowed
    }
}
```

Note: trait `|` is distinct from value-level union `|`. `Int | String` is a union type
(concrete); `Readable | Writable` is a trait disjunction (predicate).

---

### 6.3 Complement `~T`

A type satisfies `~T` if it does **not** implement trait `T`.

```
<any (Numeric & ~Float) T>   // any numeric type except Float
```

---

### 6.4 Named trait combinations

Traits are **not** first-class values — they are introduced with `trait`
declarations, never as value-like expressions the way structs and functions are.
A trait *combination* is therefore named with `trait Name = TraitExpr` (akin to a
C++ namespace alias), **not** with `let`:

```
trait ReadWrite        = Readable & Writable
trait AnyStream        = Readable | Writable
trait ImmutableSeq     = Container & ~MutableCollection

<any ReadWrite S> ...
<any ImmutableSeq C> ...
```

The right-hand side must be a trait expression (a predicate). A trait alias takes
no type parameters and introduces no runtime value; it is a pure compile-time
name for the combined predicate, usable anywhere a trait is — `any`/`some`
introducers, `where` tests, and annotations.

---

### 6.5 `is` operator

`is` tests trait or type membership, at compile time or runtime:

```
x is Int              // runtime: is x exactly Int?
x is any Comparable   // runtime: does x's type implement Comparable?
T is Comparable       // compile-time: does type T satisfy Comparable? (in where clause)
```

---

## 7. Function Types

A function type is written as a parameter type list and a return type:

```
(Int) -> String              // one positional Int parameter, returns String
(Int, String) -> Bool        // two positional parameters
(.x Int, .y Int) -> Float    // named parameters
() -> Int                    // no parameters, returns Int
(Int, *String) -> ()         // one Int, variadic Strings, returns unit
```

The `->` arrow is right-associative:
```
(Int) -> (String) -> Bool
// = (Int) -> ((String) -> Bool)
// a curried function: takes Int, returns a function from String to Bool
```

Generic function types:
```
<forall T> (T) -> T                          // identity function
<any Comparable T> (T, T) -> T               // max function
<forall T, forall U> (T, (T) -> U) -> U             // map / bind
```

Function types may appear in any type position — as struct fields, tuple elements, return
types, or generic arguments:

```
let Transform = struct (
    .name    String,
    .apply   (Float) -> Float    // function field — concrete function type
)

let handlers : [(String) -> ()]    // list of void handlers
```

---

## 8. Generics

### 8.1 Generic declarations

A generic declaration introduces one or more **type parameters** that are resolved at each
call or instantiation site. Type parameters are declared in angle brackets immediately after
the name.

**Every parameter must carry its own introducer.** A parameter is introduced either by
`forall` (unconstrained) or by `any Trait` (constrained — the `any` is mandatory). A single
introducer can never cover several names — mixed lists such as
`<forall T, U, any Comparable V, W>` are rejected because they read ambiguously. Write each
parameter out:

```
<forall T, U, any Comparable V, W>                        // ❌ chaotic
<forall T, forall U, any Comparable V, any Comparable W>  // ✅ each parameter introduced
```

Examples:

```
// Generic function
let identity = func <forall T> (.x T) -> T { x }

// Generic struct
let Pair = struct <forall T, forall U> (.first T, .second U)

// Generic trait
trait <forall C> Container {
    associated ElementType = C.ElementType
    count(.self C) -> Int
}

// Generic extension
extend <any Queryable C> C {
    filter(.self C, .pred (C.ElementType) -> Bool) -> Query(C.ElementType)
}
```

---

### 8.2 `forall` — unconstrained universal quantification

`forall T` introduces a type parameter with no constraint. It accepts any type at all:

```
let wrap = func <forall T> (.x T) -> (.value T) { (.value x) }
// wrap(42)      -> (.value 42)  : (.value Int)
// wrap("hello") -> (.value "hello") : (.value String)
```

Multiple parameters:
```
let swap = func <forall T, forall U> (.pair (.first T, .second U)) -> (.first U, .second T) {
    (.first pair.second, .second pair.first)
}
```

---

### 8.3 `any` — trait-constrained quantification

`any Trait T` introduces a type parameter constrained to implement `Trait`. Inside the
generic body, the full interface of `Trait` is available on values of type `T`:

```
let printAll = func <any Printable T> (.xs *T) -> () {
    xs |> forEach { x -> x.print() }
}
```

Multi-constraint with `&`:
```
let maxOf = func <any (Comparable & Equatable) T> (.a T, .b T) -> T {
    if a.compare(b) >= 0 { a } else { b }
}
```

The `any` introducer is mandatory — a trait or trait expression is only usable as a type when
preceded by `any`. Bare trait names appear only inside a trait expression (`(Comparable &
Equatable)`) or as the right-hand side of a `where` test (`T is Comparable`).

---

### 8.4 `where` clauses — complex constraints

When a constraint cannot be expressed as a single trait, add **one** `where` clause **after all
parameters have been introduced**. `where` accepts a compile-time boolean expression with
`and`, `or`, `not`. Its leaf constraints are `T is Trait` (trait / concrete-type test) and
`T = U` / `T != U` (type identity between two parameters):

```
let f = func <forall T, forall U where T is Comparable and U is Printable> (.x T, .y U) -> () {
    if x.compare(x) > 0 { y.print() }
}

// the two type parameters must resolve to different types
let distinct = func <forall T, forall U where T != U> (.x T, .y U) -> () { ... }
```

`where` clauses combine with constrained parameters, and a trailing comma before `where` is
allowed:
```
let g = func <any Numeric T, forall U where U is Printable and not U is Float>
             (.x T, .y U) -> () { ... }
```

Only one `where` clause is permitted per parameter list, and it is always the last item inside
the angle brackets.

---

### 8.5 Associated types

A trait may declare an **associated type** — a type member derived from the implementing type.
Associated types must be concrete (they are resolved at instantiation):

```
trait <forall Q> Queryable {
    associated ElementType = Q.ElementType
    next(.self mut Q) -> ElementType?Exhausted
}
```

`associated Name = ConcreteTypeExpr` binds `Name` to a type computed from the trait's type
parameter. Inside the trait body, `ElementType` can be used as a concrete type. Outside, it
is accessed as `Q.ElementType` once `Q` is known to implement `Queryable`.

---

### 8.6 Monomorphization vs dynamic dispatch

Generic code in ElysiaScript is by default **monomorphized** — the compiler generates a
separate specialized version for each concrete type the generic is used with. This produces
the same performance as hand-written type-specific code.

| Form | Dispatch | Performance |
|---|---|---|
| `<forall T>` / `<any Trait T>` | Monomorphized | Zero runtime overhead |
| `some Trait` | Dynamic (vtable) | One indirection per method call |
| `any Trait` in annotation | Monomorphized (concrete type inferred) | Zero runtime overhead |

The programmer controls which is used. Use `some` explicitly when heterogeneous collections or
runtime polymorphism are needed. Otherwise, `any Trait` in generics gives full performance.

---

## 9. Type Aliases and Explicit Instantiation

### 9.1 Type-context generic instantiation

Generic declarations use angle-bracket parameter lists, and generic type instantiation uses
angle brackets in type-expression contexts:

```
// Generic struct declared once
let Pair = struct <forall T, forall U> (.first T, .second U)

// Direct type annotations
let p : Pair<Int, String> = Pair(.first 42, .second "hello")
let q : Pair<Float, Float> = Pair(.first 1.0, .second 2.0)
```

The expression `Pair(.first 42, .second "hello")` is still the value constructor call.
`Pair(Int, String)` is not type instantiation; use `Pair<Int, String>` in type positions.

### 9.2 Non-strict type aliases via `use`

`use` defines a non-strict alias. A type alias expands to its right-hand side and does not
create a distinct reflection identity:

```
use IntStringPair = Pair<Int, String>
use FloatPair     = Pair<Float, Float>

// Use the alias as a type
let p : IntStringPair = Pair(.first 42, .second "hello")
let q : FloatPair     = Pair(.first 1.0, .second 2.0)
```

Use `let` for values and strict type identities. Use `use` when the declaration is intended as
an alias/macro-like replacement.

```
// Direct type context
let origin : Pair<Float, Float> = Pair(.first 0.0, .second 0.0)

// Alias when a reusable name is useful
use Point = Pair<Float, Float>
let same : Point = Pair(.first 0.0, .second 0.0)
```

### 9.3 Aliasing qualified generic types

Aliases compose naturally with all qualifiers:

```
let MaybeInt    = Int?
let ResultInt   = Int?IOError
let AsyncUser   = async User?NetworkError
let IntList     = *Int
let IntQuery    = Query(Int)

let SharedNode  = shared Node?
let OwnedBuffer = owned *Char
```

These are not new types — they are transparent aliases. `MaybeInt` and `Int?` are identical to
the compiler.

### 9.4 Library-provided aliases

The standard library provides canonical aliases for common instantiations:

```
// In standard library (illustrative):
let List      = func <forall T> () -> TypeAlias { *T }
let Optional  = func <forall T> () -> TypeAlias { T? }
let Result    = func <forall T, forall E> () -> TypeAlias { T?E }
let Async     = func <forall T> () -> TypeAlias { async T }

// User code
let IntOpt = Optional(Int)     // Int?
let IntRes = Result(Int, IOError)  // Int?IOError
```

---

## 10. Type Inference and `_`

### 10.1 The `_` wildcard in type expressions

`_` is a **type inference hole** — it tells the compiler "infer this part of the type from
context." It is valid in **any position that supports type inference**, which means annotation
and return-type positions. It is not valid in storage positions (struct/tuple field types).

```
// In let annotation
let x : _        = 42             // fully inferred: Int
let xs : *_      = 1, 2, 3        // inferred: *Int
let m : [String _] = ["a" 1]      // inferred: [String Int]

// Partial inference
let r : _?IOError  = readFile(p)  // value type inferred; error type explicit
let s : Int?_      = mayFail()    // value type explicit; error type inferred

// In return type
let f = func (.x Int) -> _ { x * 2 }      // return type inferred: Int
let g = func (.path Path) -> String?_ {   // error type inferred from body
    try readFile(path)
}

// In generic argument position
let p : Pair<_, String> = Pair(.first 42, .second "hello") // first type inferred: Int
```

### 10.2 When `_` is not valid

`_` is not valid where the compiler has no information to infer from, and not valid in storage
positions:

```
// ❌ Not valid in struct field — no inference context
let Box = struct (.value _)        // error

// ❌ Not valid with no expression to infer from
let x : _                          // error — no value to infer from

// ❌ Ambiguous — cannot infer
let f = func () -> _ { }           // error — unit () inferred; OK only if body is non-empty
```

### 10.3 `_` is not a type

`_` never denotes a concrete type — it is a **directive** to the inference engine. Two uses of
`_` in the same annotation do not necessarily refer to the same type:

```
let f = func (.x _) -> _ { x }
// x and return are both inferred independently from the call site
// If called as f(42), both become Int
// If called as f("hi"), both become String
// This is effectively <forall T> T -> T
```

This means `_` in the same declaration can produce different inferred types in different
usages — it is not a single unification variable across call sites.

---

## 11. The Type Hierarchy

The following diagram shows the full relationship between the type constructs in ElysiaScript.
"→" means "is a kind of / appears in context of".

```
Type expression
├── Concrete type          (storage positions: struct fields, tuple fields)
│   ├── Primitive          Int, Float, Bool, String, Char, Path
│   ├── Struct             let MyStruct = struct (...)
│   ├── Tuple              (Int, String) / (.x Int, .y Float)
│   ├── Pack               *T
│   ├── Dictionary         [K V]
│   ├── Function           (T, U) -> R
│   ├── Union of concrete  T | U  (both concrete)
│   └── Qualified          mut T / owned T / shared T / weak T / T? / T?E / async T
│
└── Predicate type         (annotation positions: let, params, return, patterns, where)
    ├── Constrained        any Trait T
    ├── Dynamic            some Trait
    ├── Trait conjunction  T1 & T2
    ├── Trait disjunction  T1 | T2
    ├── Trait complement   ~T
    ├── Wildcard           _  (type inference hole)
    └── Qualified          (all qualifiers also apply to predicate types)
```

Generic type parameters (`T` from `forall T`) occupy a special middle ground:
- **In scope of the declaration** they act as concrete types (may appear in storage)
- **At the call site** they are resolved to a concrete type by the compiler

---

## 12. Quick Reference

### Type qualifier syntax

```
T?           // optional — T or nil
T?E          // throwable — T or error E
async T      // pending — T not yet available
mut T        // mutable — T may be assigned to
*T           // pack — zero or more T
owned T      // unique ownership
shared T     // reference-counted
weak T       // non-owning, access yields T?
```

### Type operator syntax

```
T | U        // union (value level: either T or U)
T & U        // trait conjunction (predicate only)
~T           // trait complement (predicate only)
```

### Generic parameter syntax

```
<forall T>                              // unconstrained
<forall T, forall U>                    // two unconstrained
<any Trait T>                           // constrained to Trait
<any (T1 & T2) C>                       // constrained to both
<forall T where T is A and T is B>      // explicit where clause
<forall T, forall U where T != U>       // cross-parameter constraint
```

### Explicit instantiation and aliases

```
GenericType<TypeArg1, TypeArg2>
use ConcreteType = GenericType<TypeArg1, TypeArg2>

// Examples:
use IntStringPair = Pair<Int, String>
let MaybeUser     = User?
let UserResult    = User?NetworkError
let PendingUser   = async User?NetworkError
let IntList       = *Int
```

### Where each type form is valid

| Type form | Struct/tuple field | `let` annotation | Param annotation | Return type | Pattern |
|---|---|---|---|---|---|
| Concrete (`Int`, `String`, ...) | ✅ | ✅ | ✅ | ✅ | ✅ |
| Generic param `T` (in scope) | ✅ | ✅ | ✅ | ✅ | ✅ |
| `T?`, `T?E`, `async T` | ✅ | ✅ | ✅ | ✅ | ✅ |
| `mut T`, `owned T`, `shared T`, `weak T` | ✅ | ✅ | ✅ | ✅ | ✅ |
| Union `T \| U` (concrete) | ✅ | ✅ | ✅ | ✅ | ✅ |
| `any Trait` | ❌ | ✅ | ✅ | ✅ | ✅ |
| `some Trait` | ❌ (bare) / ✅ (with `owned`/`shared`) | ✅ | ✅ | ✅ | ✅ |
| Trait combinator `T & U`, `~T` | ❌ | ✅ | ✅ | ✅ | ✅ |
| Wildcard `_` | ❌ | ✅ | ✅ | ✅ | ❌ |
| `forall T` | ❌ (standalone) | ❌ | ❌ | ❌ | ❌ |