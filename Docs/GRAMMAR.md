# ElysiaScript Formal Grammar

> Status: reference grammar for the current v0.1 implementation.
>
> This document describes the core parser grammar in EBNF form. EBNF operators
> such as `?`, `*`, and `+` are shorthand for ordinary CFG productions. The
> implementation uses a recursive-descent parser with Pratt parsing for
> expressions, so the expression grammar below is written by precedence level.

---

## 1. Notation

```ebnf
NonTerminal  ::= production ;
optional     ::= item? ;
zeroOrMore   ::= item* ;
oneOrMore    ::= item+ ;
choice       ::= A | B | C ;
terminal     ::= "literal-token" ;
```

Lexical terminals such as `Identifier`, `Integer`, and `String` are produced by
the lexer. Semicolons may be explicit or inserted automatically by the lexer at
line boundaries where the previous token can end a statement.

---

## 2. Lexical Tokens

```ebnf
Identifier       ::= regularIdentifier | escapedIdentifier ;
QualifiedName    ::= Identifier (("." | "::") Identifier)* ;

Literal          ::= Integer | Float | String | Path | "true" | "false" | "nil" | "empty" ;
EnvVar           ::= "$" Identifier ;
ClosureArg       ::= "$" Integer | "$" | "$(" Expr ")" ;

Terminator       ::= ";" ;
```

Comments and whitespace are not grammar tokens:

```ebnf
LineComment      ::= "//" charactersUntilLineEnd ;
BlockComment     ::= "/*" charactersUntilMatchingClose "*/" ;
```

---

## 3. Program Structure

```ebnf
Program          ::= Terminator* DeclList EOF ;
DeclList         ::= (Decl Terminator*)* ;

Decl             ::= DslDecl
                   | DecoratedDecl
                   | ModifiedDecl
                   | TraitDecl
                   | ExtendDecl
                   | ModuleDecl
                   | ImportDecl
                   | Expr ;

DecoratedDecl    ::= "@" QualifiedName DecoratorArgs? Decl ;
DecoratorArgs    ::= "(" (Expr ("," Expr)* ","?)? ")" ;

ModifiedDecl     ::= Visibility? StorageModifier? IntrinsicModifier? ModifiedCoreDecl ;
Visibility       ::= "export" | "internal" ;
StorageModifier  ::= "static" ;
IntrinsicModifier ::= "intrinsic" ;
ModifiedCoreDecl ::= LetDecl | MacroDecl | UseDecl | EmitDecl ;
```

The current parser accepts modifiers in the order shown above: visibility,
then `static`, then `intrinsic`.

---

## 4. Declarations

```ebnf
LetDecl          ::= "let" "mut"? Binding TypeAnnotation? "=" Expr ;
Binding          ::= Identifier | Pattern ;
TypeAnnotation   ::= ":" Type ;

MacroDecl        ::= "macro" Identifier "=" Expr ;

UseDecl          ::= "use" Identifier UseParams? "=" (Type | Expr) ;
UseParams        ::= "(" (UseParam ("," UseParam)* ","?)? ")" ;
UseParam         ::= Identifier ":" Type ;

EmitDecl         ::= "emit" Expr? ;

TraitDecl        ::= "trait" GenericParams? Identifier TraitBody
                   | "trait" Identifier "=" Type ;
TraitBody        ::= "{" TraitMemberList "}" ;
TraitMemberList  ::= (TraitMember Terminator*)* ;
TraitMember      ::= AssociatedTypeDecl | MethodDecl | Decl ;

AssociatedTypeDecl ::= "associated" Identifier "=" Type ;

ExtendDecl       ::= "extend" GenericParams? Type ExtendWhere? ExtendBody ;
ExtendWhere      ::= "where" Expr ;
ExtendBody       ::= "{" ExtendMemberList "}" ;
ExtendMemberList ::= (ExtendMember Terminator*)* ;
ExtendMember     ::= AssociatedTypeDecl | MethodDecl | PropertyDecl | Decl ;

MethodDecl       ::= Identifier GenericParams? ParamList ReturnType? Block? ;
PropertyDecl     ::= Identifier "{" PropertyAccessor* "}" ;
PropertyAccessor ::= "get" Block | "set" ParamList? Block? ;

ModuleDecl       ::= "module" Identifier ("." Identifier)* ;
ImportDecl       ::= "import" ImportPath ImportAlias? ;
ImportPath       ::= Identifier (("." | "::") (Identifier | "*"))* ;
ImportAlias      ::= "as" Identifier ;

DslDecl          ::= DslBlock ;
```

Intrinsic declarations may omit the initializer after `=` for signature-only
bindings in implementation files.

---

## 5. Generic Parameters

```ebnf
GenericParams    ::= "<" GenericParamList GenericWhere? ">" ;
GenericParamList ::= (GenericParam ("," GenericParam)*)? ;
GenericParam     ::= "forall" Identifier
                   | "any" Type Identifier ;
GenericWhere     ::= "where" WhereExpr ;

WhereExpr        ::= WhereOr ;
WhereOr          ::= WhereAnd ("or" WhereAnd)* ;
WhereAnd         ::= WhereNot ("and" WhereNot)* ;
WhereNot         ::= "not"? WhereAtom ;
WhereAtom        ::= "(" WhereExpr ")"
                   | Expr "is" TypePrimary
                   | Expr ("=" | "!=") Expr
                   | Expr ;
```

---

## 6. Blocks, Parameters, and Arguments

```ebnf
Block            ::= "{" DeclList "}" ;
BlockOrExpr      ::= Block | Expr ;

ParamList        ::= "(" ParamSeq? ")" ;
ParamSeq         ::= NamedParamSeq | PositionalParamSeq ;
NamedParamSeq    ::= NamedParam ("," NamedParam)* ","? ;
PositionalParamSeq ::= PositionalParam ("," PositionalParam)* ","? ;
NamedParam       ::= "." MemberName Type DefaultValue? ;
PositionalParam  ::= Type DefaultValue? ;
DefaultValue     ::= "=" Expr ;

ReturnType       ::= "->" Type ;

ArgList          ::= "(" ArgSeq? ")" ;
ArgSeq           ::= NamedArgSeq | PositionalArgSeq ;
NamedArgSeq      ::= NamedArg ("," NamedArg)* ","? ;
PositionalArgSeq ::= PositionalArg ("," PositionalArg)* ","? ;
NamedArg         ::= "." MemberName "ref"? Expr ;
PositionalArg    ::= "ref"? Expr ;

MemberName       ::= Identifier | "self" | keywordUsedAsMemberName ;
```

Named and positional parameters may not be mixed in one parameter list. Named
and positional arguments follow the same syntactic convention.

---

## 7. Expressions

```ebnf
Expr             ::= PipeExpr ;

PipeExpr         ::= CatchExpr ("|>" CatchExpr)* ;

CatchExpr        ::= NullCoalExpr CatchSuffix? ;
CatchSuffix      ::= "catch" CatchArm ("catch" CatchArm)* ;
CatchArm         ::= Block
                   | "{" Identifier "->" Expr Terminator* DeclList? "}"
                   | TypePrimary Identifier? Block ;

NullCoalExpr     ::= OrExpr ("??" NullCoalExpr)? ;
OrExpr           ::= AndExpr ("or" AndExpr)* ;
AndExpr          ::= CompareExpr ("and" CompareExpr)* ;

CompareExpr      ::= RangeExpr (CompareOp RangeExpr | "is" Type)* ;
CompareOp        ::= "=" | "!=" | "<" | ">" | "<=" | ">=" ;

RangeExpr        ::= AddExpr (RangeOp AddExpr?)? ;
RangeOp          ::= ".." | "..." ;

AddExpr          ::= MulExpr (("+" | "-") MulExpr)* ;
MulExpr          ::= PrefixExpr (("*" | "/" | "%") PrefixExpr)* ;

PrefixExpr       ::= PrefixOp PrefixExpr | PostfixExpr ;
PrefixOp         ::= "not" | "-" | "!" | "try" | "try?" | "try!" | "await" | "ref" | "*" ;

PostfixExpr      ::= PrimaryExpr PostfixSuffix* ;
PostfixSuffix    ::= FieldAccess
                   | OptionalFieldAccess
                   | ArgList
                   | TrailingClosure
                   | ApplicationArg ;
FieldAccess      ::= "." (MemberName | Integer) ;
OptionalFieldAccess ::= "?." (MemberName | Integer) ;
TrailingClosure  ::= Closure ;
ApplicationArg   ::= PrimaryExpr ;
```

`=` is parsed as mutation assignment when the left-hand side is assignable; in
other contexts it is the equality operator. Application syntax is the bare-arg
call form, for example `f x`.

### Primary Expressions

```ebnf
PrimaryExpr      ::= Literal
                   | EnvVar
                   | ClosureArg
                   | "_"
                   | DslBlock
                   | "quote" Block
                   | Identifier
                   | "self"
                   | TupleOrGrouped
                   | Closure
                   | DictLiteral
                   | IfExpr
                   | GuardExpr
                   | MatchExpr
                   | LazyExpr
                   | ReturnExpr
                   | ThrowExpr
                   | FuncExpr
                   | StructExpr
                   | EnumExpr ;

TupleOrGrouped   ::= "(" ")"
                   | "(" TupleElem ("," TupleElem)* ","? ")" ;
TupleElem        ::= "." MemberName Expr | Expr ;

DictLiteral      ::= "[" DictEntrySeq? "]" ;
DictEntrySeq     ::= DictEntry ("," DictEntry)* ","? ;
DictEntry        ::= Expr Expr ;

IfExpr           ::= "if" Expr Block ElseClause? ;
ElseClause       ::= "else" (IfExpr | Block) ;

GuardExpr        ::= "guard" GuardLetOrCondition "else" Block ;
GuardLetOrCondition ::= "let" Identifier TypeAnnotation? "=" Expr
                      | Expr ;

MatchExpr        ::= "match" Expr "{" CaseArmList "}" ;
CaseArmList      ::= (CaseArm Terminator*)* ;
CaseArm          ::= "case" Pattern CaseGuard? "->" Expr ;
CaseGuard        ::= "where" Expr ;

LazyExpr         ::= "lazy" Block ;
ReturnExpr       ::= "return" Expr? ;
ThrowExpr        ::= "throw" TypeTag? Expr? ;
TypeTag          ::= Identifier ;
```

`TypeTag` is accepted for uppercase identifiers by parser convention.

---

## 8. Closures and Function-like Expressions

```ebnf
Closure          ::= BlockClosure | ExplicitClosure | CaseClosure ;

BlockClosure     ::= "{" DeclList "}" ;
ExplicitClosure  ::= "{" ClosureParamList "->" Expr ClosureTail? "}" ;
ClosureParamList ::= Identifier ("," Identifier)* ;
ClosureTail      ::= Terminator* DeclList? ;

CaseClosure      ::= "{" CaseArmList "}" ;

FuncExpr         ::= "func" GenericParams? ParamList ReturnType? Block ;
StructExpr       ::= "struct" GenericParams? StructFieldList ;
StructFieldList  ::= "(" StructFieldSeq? ")" ;
StructFieldSeq   ::= StructField ("," StructField)* ","? ;
StructField      ::= "." Identifier Type ;

EnumExpr         ::= "enum" "{" EnumCaseList "}" ;
EnumCaseList     ::= (EnumCase Terminator*)* ;
EnumCase         ::= Identifier EnumPayload? ;
EnumPayload      ::= "(" StructFieldSeq? ")" ;
```

---

## 9. Patterns

```ebnf
Pattern          ::= PatternPrimary PatternSuffix* ;
PatternSuffix    ::= ":" Type | "%" Pattern ;

PatternPrimary   ::= "_"
                   | DslBlock
                   | "=" Expr
                   | ":" Type
                   | NamedTuplePattern
                   | ListPattern
                   | ConstructorPattern
                   | StrictTypePattern
                   | EnumCasePattern
                   | BindingPattern
                   | LiteralPattern ;

NamedTuplePattern ::= "(" NamedPatternField ("," NamedPatternField)* ","? ")" ;
NamedPatternField ::= "." Identifier NamedPatternTail? ;
NamedPatternTail  ::= "=" Pattern | ":" Type | "%" Pattern ;

ListPattern      ::= "(" ListPatternElem ("," ListPatternElem)* ","? ")" ;
ListPatternElem  ::= "*"? Pattern ;

ConstructorPattern ::= TypeIdentifier Pattern ;
StrictTypePattern ::= TypeIdentifier Identifier ;
EnumCasePattern  ::= TypeIdentifier ;
BindingPattern   ::= Identifier ;
LiteralPattern   ::= Literal ;

TypeIdentifier   ::= Identifier ;
```

The parser treats uppercase-leading identifiers specially in pattern position:
they may denote enum cases, constructors, or strict type patterns depending on
the following token.

---

## 10. Types

```ebnf
Type             ::= TypePrimary TypeSuffix* ;

TypeSuffix       ::= "?"
                   | "?" TypePrimary
                   | "|" TypePrimary TypeSuffix*
                   | "&" TypePrimary TypeSuffix* ;

TypePrimary      ::= "_"
                   | DslBlock
                   | "mut" TypePrimary
                   | "ref" TypePrimary
                   | "owned" TypePrimary
                   | "shared" TypePrimary
                   | "weak" TypePrimary
                   | "async" TypePrimary TypeSuffix*
                   | "any" TypePrimary TypeSuffix*
                   | "some" TypePrimary TypeSuffix*
                   | "*" TypePrimary
                   | "~" TypePrimary
                   | DictType
                   | ParenType
                   | NamedType ;

DictType         ::= "[" Type Type "]" ;

ParenType        ::= "(" TypeFieldSeq? ")" FunctionTypeTail? ;
TypeFieldSeq     ::= NamedTypeFieldSeq | PositionalTypeSeq ;
NamedTypeFieldSeq ::= NamedTypeField ("," NamedTypeField)* ","? ;
NamedTypeField   ::= "." MemberName Type ;
PositionalTypeSeq ::= Type ("," Type)* ","? ;
FunctionTypeTail ::= "->" Type ;

NamedType        ::= QualifiedTypeName TypeArgs? ;
QualifiedTypeName ::= Identifier ("." Identifier)* ;
TypeArgs         ::= "<" (Type ("," Type)* ","?)? ">" ;
```

`T?` is an optional type. `T?E` is a throwable type. `T | U` is a union type,
and `T & U` is a trait-conjunction type.

---

## 11. DSL Blocks

```ebnf
DslBlock         ::= "#" QualifiedName "{:" DslToken* ":}" ;
DslToken         ::= anyTokenExceptUnbalancedDslClose
                   | DslBlock ;
```

The core parser only recognizes the outer DSL block and preserves its token
stream. DSL-specific syntax, such as `#query`, is parsed by the corresponding
macro or expander after the core parse.

---

## 12. Operator Precedence

From lowest to highest precedence:

| Level | Operators / forms | Associativity |
|---|---|---|
| 10 | `|>` | left |
| 15 | `catch` | left |
| 20 | `??` | right |
| 30 | `or` | left |
| 40 | `and` | left |
| 50 | `=`, `!=`, `<`, `>`, `<=`, `>=` | left |
| 52 | `is Type` | postfix-like |
| 55 | `..`, `...` | right/open-ended |
| 70 | `+`, `-` | left |
| 80 | `*`, `/`, `%` | left |
| 85 | prefix `not`, `-`, `!`, `try`, `await`, `ref`, `*` | prefix |
| postfix | calls, field access, optional field access, trailing closures | left |

---

## 13. Known Grammar Boundaries

- This document describes the parser-level grammar, not all semantic checks.
- Some parser decisions are convention-based, such as uppercase identifiers in
  type-tag and pattern positions.
- DSL block bodies are token streams from the core grammar's point of view.
- String interpolation parses embedded expression source recursively, but the
  surrounding string literal is lexical.
- Automatic semicolon insertion is performed by the lexer before parsing.