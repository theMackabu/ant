# Architecture

Status: active
Last reviewed: 2026-09-10
Owner: theMackabu

This document is the top-level map for Ant's runtime and build graph. It is
meant to answer "where should this change live?" before anyone starts editing.

## Design Priorities

- Keep the runtime small and fast to start.
- Prefer explicit, in-repo implementations over opaque build-time magic.
- Isolate third-party code under `vendor/` and keep Ant-owned logic in `src/`,
  `include/`, `meson/`, `tools/`, and `tests/`.

## Runtime Layers

### Process and startup

- `src/main.c` is the CLI executable entrypoint: it plans the run mode from
  the parsed options, then runs watch mode or creates the runtime and
  dispatches to the chosen entry.
- `src/ant.c` and `src/runtime.c` handle runtime initialization and shared
  process setup.
- `src/cli/` contains command-line specific behavior: `startup.c` (crash
  handler, signals, console colors, `ANT_DEBUG`), `options.c` (global flags,
  the argtable, help and version), `commands.c` (the subcommand table and
  routing of subcommands and bare package scripts), `entry.c` (eval, stdin,
  module and file entrypoints), `daemon.c` (the sandbox daemon request loop),
  and the version, compile, registry and package commands.
- `src/sandbox/` is the microVM sandbox host: the CLI command, image assets,
  the host/guest frame transport, and the VM helper process.
  `src/sandbox/backends/` holds the hypervisor loops (`darwin/` for
  Hypervisor.framework, `linux/` for KVM) and the shared board and kernel
  loader. Everything the guest can talk to (virtio devices, PCI routing, the
  user-mode NAT, the 9p server) is Rust in `src/rust/src/sandbox`; C holds
  opaque handles and calls it through the generated `ant_sandbox_devices.h`.
  Meson defines `ANT_HAVE_SANDBOX` where the sandbox is built. Windows builds,
  `-Dsandbox=disabled` builds and the `ant-runtime` binary have no sandbox code
  and no `ant:sandbox` module.

### JavaScript engine

- `src/silver/` contains the language pipeline: lexer, parser, compiler,
  directives, VM glue, and bytecode operations. `src/silver/ast.c` owns AST
  nodes and the AST queries the compiler shares; the parser lives in
  `src/silver/parser/` and the bytecode compiler in `src/silver/compiler/`,
  each with a private `*_internal.h` for state and helpers shared between its
  files.
- `src/jit/` contains Silver's native JIT compiler, MIR emission, and JIT/OSR
  runtime entrypoints. Its Silver-facing interface is `include/silver/jit.h`.
- `src/gc/` contains memory management primitives and object/string handling.
- `src/regexp/` is the RegExp core, in C++ behind the C header
  `include/regexp/regexp.h`. `syntax/` parses a pattern and analyses it,
  `native/` compiles and runs Ant's own backtracking engine, `pcre2/`
  translates to PCRE2 and runs it, and `unicode/` holds property and case
  data. `program.cc` picks the engine for a pattern, `cache.cc` caches
  compiled patterns, and `find.cc` is the literal search. A new piece of
  syntax starts in `syntax/parser.cc` and then needs both backends:
  `native/compiler.cc` and `pcre2/translate.cc`. The JavaScript-facing RegExp
  object and its methods live in `src/modules/regex/` and only use the header.
- Files like `src/errors.c`, `src/descriptors.c`, and `src/shapes.c` support
  core engine behavior shared across subsystems.

Silver's headers separate data definitions from execution helpers:

- `include/silver/engine.h` defines VM, frame, closure, and function layouts,
  basic accessors, and runtime entry declarations.
- `include/silver/feedback.h` contains type feedback, specialization tracking,
  and JIT tiering helpers; it depends on the engine definitions.
- `src/silver/ops/async.h` implements async/TLA entry and await operations;
  it also depends on the engine definitions.
- `include/silver/call.h` owns call preparation, dispatch, and cleanup. It
  includes the feedback and async helpers before defining call dispatch.
- `src/silver/ops/calls.h` implements call bytecodes using those shared helpers.

Consumers include the header for the operations they use. Keep `engine.h`
independent of call, feedback, and opcode implementation headers so consumers
of VM definitions do not create an include cycle.

Constructor context belongs to an invocation. JS frames and JIT invocation
arguments carry `new.target`; native callbacks receive it explicitly through
`ant_params_t`. Ordinary internal calls pass `Ant_Value_Undefined`, helpers delegating
the same construction preserve its target, and separate constructions use
their own target. Native constructors link a C-stack frame to root the target
across GC and re-entry. Direct eval receives the lexical target explicitly.
Reserve `ant_params_t` for callbacks using the `ant_cfunc_t` ABI. Internal
helpers use `ant_native_params_t` for the shared `js`, `args`, and `nargs`
parameters, followed by any helper-specific parameters. Include an explicit
constructor target only when the implementation needs it. `ant_params_t`
extends that shared prefix with `call_new_target` for the callback ABI.
There is no ambient `ant_t::new_target` field.

For JIT fallback, inline-cache lifetime, and GC ownership rules, read the
focused [runtime invariants](docs/repo/runtime-invariants.md) reference.

### Host platform surface

- `src/modules/` implements built-in modules and runtime-facing JS APIs.
  Core code never calls a host-only module (anything using libuv or absent
  from `packages/wasm`) by name: its lifecycle, GC roots, per-object marking
  and finalization go through `src/modules/host.c`, which the wasm package
  replaces with `packages/wasm/src/stub/host.c`. The microtask queue lives in
  `src/modules/microtasks.c` and is shared by native and wasm builds; timers
  and immediates stay in `src/modules/timer.c`.
- `Intl` is split in two. `src/modules/intl/` is the JS-facing glue: option
  reading, brand checks, internal slots and `resolvedOptions`. Formatting,
  collation, segmentation and locale canonicalization run in Rust on ICU4X
  (`src/rust/src/intl`), behind the scalar-and-handle functions declared in
  `include/modules/intl_icu.h`. The build generates compressed English data
  by feature. The Rust provider inflates each group and caches typed records
  on demand. Non-English locales resolve to the default.
- `src/builtins/` holds bundled shims and
  Node-compatible modules. `src/builtins/ant/shell.mjs` exposes `ant:shell`.
  The first tagged template loads the parser and compiler synchronously so
  syntax errors surface at the call site. Execution loads `runtime.mjs` in
  `src/builtins/ant/internal/shell/`, which dispatches commands and submits
  process graphs through `src/modules/shell.c` and `src/modules/process_plan.c`.
  `builtins.mjs` indexes command names and loads each family on first use.
  When adding a builtin, list its names there and register its handler in
  `builtins/`. Shell state lives in `context.mjs`,
  with variable operations in `variables.mjs`, word expansion in `expansion.mjs`,
  and descriptor handling in `redirects.mjs` and `io.mjs`.
  Shells and individual commands default to `.stdio('capture')`, which uses
  empty stdin and collects stdout and stderr. `.stdio('inherit')` borrows
  descriptors 0, 1 and 2. Pipelines and redirects can override those descriptors.
  Inherited output goes directly to the parent and leaves the result buffers
  empty. `.quiet(false)` mirrors captured output and has no effect on inheritance.
- `src/http/`, `src/net/`, and `src/streams/` provide protocol, networking, and
  streaming support.
- `src/esm/` handles module loading, export wiring, and built-in bundle access.

Well-known symbol identities belong to the isolate's `sym` fields.
`include/symbol_list.h` is a repeatedly included X-macro list used to declare,
initialize, publish, and trace those identities. Iterator result construction,
array/string iterators, and native iterator dispatch belong to
`src/modules/iterator.c` and `include/modules/iterator.h`. Native registrations
retain their prototype and original `next` method in an isolate-owned registry;
dispatch uses the fast path only when both identities match the captured method.

Native and embedded startup initialize Symbol, core intrinsic symbol properties,
Iterator, and Generator in that order, before primordial capture.
Symbol initialization does not initialize the other modules.
`ant_runtime_init` creates the Ant object. After Symbol initialization,
`init_builtin_module` installs its tag, build metadata, and methods in C.
Full runtime startup captures primordials, pins the initial objects, and
freezes Ant before any user JavaScript runs.

### Tooling and generated inputs

- `src/tools/gen_builtins.js` bundles independently loadable JavaScript modules
  with Rolldown. Leading `// @ant:` directives set per-module options:
  `compact_on_build` strips whitespace and simplifies syntax but keeps names;
  `mangle_on_build` also shortens local names. Only mangle internal modules
  whose errors never reach user code, so user-visible stack traces and function
  names stay readable. `prefix_only` drops the unprefixed alias.
- `src/cli/messages.toml` stores the runtime and command-line message catalog.
- `src/pkg/` is the package manager's Ant layer: registry config, `ants.land`
  compatibility, lifecycle scripts, global installs, the `ant.lockb`
  migration and the commands upm lacks. It is bundled with
  [upm](https://github.com/unjs/upm), fetched by `vendor/upm.wrap` and patched
  by `vendor/packagefiles/patches/upm-*.patch`, into the builtin
  `ant:internal/pkg`. `src/cli/commands.c` routes every package command
  through it. The quick path imports `src/pkg/run.ts` directly. During bundling,
  `gen_builtins.js` redirects upm's `api.ts` import of `./run.ts` to the same
  adapter. Both paths run package scripts with `ant:shell` syntax, inherited
  stdio and signal forwarding. On Windows, only stages that resolve to
  `.cmd` or `.bat` files go through `ComSpec` with batch argument quoting.
  Install lifecycle scripts have a separate runner in `src/pkg/lifecycle/`.
- TypeScript stripping is provided by the Skim Meson subproject.
- `meson/` and the root [meson.build](meson.build) describe the build graph,
  dependency setup, and custom code generation targets.

### Embedding packages

- `include/embed.h` and `src/embed.c` are the macro-free C ABI for native
  hosts (`Ant_Embed_*`): opaque values, out-parameter error reporting, rooted
  handles, host functions and module loaders. `meson/embed.mjs` packages it
  with the merged `libant.a` as the `embed` target.
- `packages/embedding/{rust,zig,cxx}` wrap that ABI for Rust, Zig and C++.
  They link the packaged archive and include no engine headers other than
  `embed.h`.
- `packages/wasm/` builds the Silver parser, bytecode interpreter, and GC as a
  single reactor. C and C++ target `wasm32-wasip1`. Rust targets
  `wasm32-unknown-unknown` and uses the same wasi-libc heap. The generated
  wasm-bindgen bindings are scoped to each instance. `packages/wasm/src/bindings.rs`
  owns the isolate and calls `Ant_Embed_*` through the Rust embedding
  declarations. `values.rs` converts host and guest values directly, roots
  guest references during traversal, and enforces transfer limits.
  `bridge.c` handles engine-specific operations and `wasi.c` implements
  the reactor's environment, clock and descriptor adapters. The final
  module must match `packages/wasm/contract.json`. The CLI, JIT, and
  native modules stay outside the reactor.

## Tests and Validation

- `tests/` contains focused runtime tests.
- `examples/spec/` is the main spec regression suite.
- `tools/test262/` and `tools/wpt/` support broader conformance and standards work.
- See [docs/repo/testing.md](docs/repo/testing.md) for the recommended command
  set by change type.

## Change Placement Guidelines

- Parser, bytecode, and interpreter execution semantics belong under `src/silver/`.
- Native JIT analysis, lowering, and runtime integration belong under `src/jit/`.
  The JIT depends on Silver bytecode, frame, closure, and feedback definitions.
- Heap, string, or lifetime bugs usually belong under `src/gc/`.
- Built-in API behavior should land in `src/modules/`, `src/builtins/`, or
  `src/esm/` depending on whether the change is C runtime code, bundled JS, or
  module-loader plumbing.
- A native module may be written in C++ against `include/native.hh`, which
  wraps the C API without adding cost: a word-sized `Value`, scoped GC roots,
  `Ant_Try` error propagation, typed native state with destructors, and
  function entry points generated from plain C++ functions.
  `tests/test_native_module.cc` is the reference module.
- Networking and protocol work should stay in `src/http/`, `src/net/`, or
  `src/streams/` unless it is only wiring.
- Build graph changes should prefer `meson/` or `meson.build`; avoid burying
  build logic in ad-hoc shell scripts.
- Browser and Node embedding changes belong in `packages/wasm/`; keep the C
  ABI explicit and verify its complete import/export surface during the build.
- Native host API changes belong in `include/embed.h` and `src/embed.c`. Add
  the function to all three packages under `packages/embedding/` and to
  `tests/test_embed.c` in the same change.

## Boundaries To Preserve

- Do not hand-edit third-party code in `vendor/` unless the task is explicitly a
  vendored dependency change.
- Do not check durable architecture knowledge into `todo/`; use
  `docs/repo/` for stable reference docs.
- Keep generated outputs reproducible. If a generated file changes, update or
  document the generator path in the same change.
