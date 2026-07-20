# Security Model

ElysiaScript exposes host operations through explicit, deny-by-default capabilities.
This boundary prevents scripts from accidentally using shell, environment, or
out-of-root filesystem access that the embedding application did not grant.

It is not an operating-system sandbox. It does not constrain CPU, memory, native-code
bugs, or syscalls made outside ElysiaScript's host builtins. Run untrusted remote code
inside an OS isolation boundary such as a container or platform sandbox. Treat an
untrusted script like a local program: every granted OS or process builtin exercises
the corresponding host permission.

Resource limits are defensive bounds, not a full memory sandbox. The compiler and
runtime enforce configured limits for source and line bytes, diagnostics, recursion,
AST growth, imports/modules, collection cloning, directory enumeration, content reads,
and process stdout/stderr capture. Hosts that execute untrusted code should still use
an OS-level memory and CPU boundary.

## Capabilities

The CLI starts with all host permissions disabled:

- `--allow-shell` permits `/bin/sh -c` execution through `run`.
- `--allow-env` permits reads from the environment snapshot captured when the session
  is created.
- `--allow-fs-outside-root` permits absolute paths outside the session filesystem root.

Permissions are shared by modules in one top-level execution session, but separate
runners and REPLs have independent sessions and logical current directories.

Shell permission does not imply environment permission. Without `--allow-env`, a child
shell receives only `PATH=/usr/bin:/bin` and `LANG=C`. With both permissions, it receives
the immutable environment snapshot owned by that session.

## Filesystem boundary

Packaged scripts are rooted at their package root. Standalone scripts are rooted at the
entry file's parent directory; inline and REPL sessions are rooted at the process
startup directory.

Rooted operations resolve components through directory descriptors. They reject `..`,
intermediate symlinks, and final symlinks for file and directory operations. This avoids
the check-then-open race created by validating a string path before reopening it.
Absolute paths outside the root are accepted only with
`--allow-fs-outside-root`.

## Process execution

`run` deliberately retains shell-string semantics. Treat command strings as shell
programs: interpolating untrusted data into them can cause command injection.

Standard output and standard error are captured through separate pipes with independent
16 MiB default limits. If either limit is exceeded, ElysiaScript terminates the child
process group, drains and closes its pipes, and reaps the child. It creates no
predictable temporary output files.

## Runtime lifecycle

Module execution is owned by `ModuleRuntime`. Closing a runtime rejects new work,
waits for active calls and async tasks, detaches registry-visible entries, and tears
down evaluator, diagnostic, environment, and domain state in a fixed order. Lifecycle
regression tests use live-object counters for runtimes and environments; they do not
use RSS decreases as a leak gate because allocator caches can keep RSS stable after
objects are destroyed.

Runtime values use typed payload storage and copy-on-write collection containers.
Bounded cloning applies to value snapshots and field unwrapping paths so deep or cyclic
payloads fail with controlled diagnostics instead of unbounded recursion.

## Embedding guidance

Create one `HostSession` per top-level execution domain and grant the smallest required
policy. Pass that session through the module loader so imported modules cannot acquire a
different ambient policy. Do not mutate the process environment concurrently while
creating a session that snapshots it; portable POSIX does not provide synchronization
for that operation.
