# ElysiaScript Systematic Optimization Design

## Source of truth

`OPTIMIZATION.md` is the normative design and acceptance specification. This
document records the execution decisions confirmed before implementation and
does not replace or weaken any requirement in that specification.

## Scope and order

Implement all Tasks 1–11 in dependency order:

1. Task 1, then Task 2.
2. Task 3, then Tasks 4 and 5.
3. After Tasks 3 and 5, implement Task 7, then Task 8, then Task 6.
4. After P0 and P1 stabilize, implement Task 9, then Task 10.
5. Task 11 may proceed after Task 1, provided CI-related files do not conflict.

Behavior changes use test-driven development. Each task remains a focused
change and is verified with the gates specified in `OPTIMIZATION.md`.

## Toolchain

Local C++ configuration and verification must use Homebrew GCC 16:

```sh
CC=/opt/homebrew/bin/gcc-16
CXX=/opt/homebrew/bin/g++-16
```

Apple Clang is not an accepted substitute for optimization verification.
CMake 4.3.4 and Homebrew LLVM 22 formatting/static-analysis tools are available
locally.

## CI constraint

No online runner with GCC 16, CMake 4, and confirmed repository labels is
currently available. Task 1 therefore delivers `Scripts/check.sh` and local
gates, removes the `.github/` ignore only when a trackable workflow is ready,
and does not add a workflow that would remain permanently queued. CI workflow
creation is deferred until the runner prerequisite is satisfied.

## Verification and commits

The existing baseline is 935 passing tests at `main@dbaf5e9`. Each behavior
fix first demonstrates a stable failure on the old behavior, then passes after
the smallest implementation. ASan+UBSan and TSan use separate GCC 16 builds.
Commits follow the boundaries and messages defined in `OPTIMIZATION.md`; no
adjacent refactoring or whole-file formatting is mixed into safety fixes.
