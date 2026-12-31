# Testing Guide

Status: active
Last reviewed: 2026-09-10
Owner: theMackabu

This guide keeps validation proportional to the change while still protecting runtime behavior.

## Common Commands

- Build the configured tree: `maid build`
- Fresh setup and build: `maid setup && maid build`
- Run one runtime test: `./build/ant tests/test_<name>.cjs`
- Run the spec suite: `./build/ant examples/spec/run.js --all`
- Run test262: `tools/test262/run.sh build/ant results.json`
- Validate repo knowledge docs: `ant run knowledge`
- Validate changed-file boundaries: `ant run structure`
- Ask the harness what to run for the current diff: `ant run validate_changes`

## Validation By Change Type

### Runtime behavior in `src/modules/`, `src/esm/`, or `src/builtins/`

- Run the most specific `tests/test_<name>.cjs` coverage you can find or add.
- Run `./build/ant examples/spec/run.js <spec_name>` when the change affects shared runtime
  semantics or built-ins used broadly across the platform.
- Test servers listen on one address: `server.listen(0, '127.0.0.1', ...)`. Without it
  macOS can pick a port that another app holds for `127.0.0.1`, and that app answers.

### Engine behavior in `src/silver/`, `src/jit/`, `src/gc/`, or runtime core files

- Rebuild with `maid build`.
- Run focused regression tests first.
- Run `./build/ant examples/spec/run.js --all` before landing behavior changes.
- JIT changes: run `tests/test_jit_*` and `tests/test_opt_*` in the default
  mode and with `ANT_DEBUG=opt:off`. The `ANT_DEBUG` key `opt` takes `off`
  (template JIT only), `force` (compile functions the optimizing tier would
  leave to the template JIT) and `verify` (IR and register allocation
  verifiers); `dump/opt` takes `graph` (bytecode, graphs, allocation) and
  `stats` (generic steps and slow paths by site, compile totals). The values
  reach child processes through the environment. Tests that assert template
  JIT output (`dump/vm:jit`, `jit: compiled` lines) pin `opt:off`. The
  opt-tier assertions in `tests/test_opt_*` run on arm64 and x86-64 macOS and
  Linux.

#### Forcing collections

Build with `-Dc_args=-DANT_GC_VERIFY`, then set these when running a script:

- `ANT_GC_STRESS=N`: collect at every Nth stress point.
- `ANT_GC_STRESS_MINORS=N`: run N minor collections between full ones. The
  default is 0, so every forced collection is full.
- `ANT_GC_STRESS_WINDOW=N`: also collect naturally after about N new objects or
  closures.
- `ANT_GC_STRESS_SKIP=N`: ignore the first N stress points, to narrow down
  where a failure starts.
- `ANT_GC_STRESS_REPORT=1`: print the number of stress points at exit.

### Intl changes in `src/modules/intl/` or `src/rust/src/intl/`

- Behaviour is covered by `tests/test_intl*.cjs`; run the ones that match the
  constructor you changed, or all of them for shared code in
  `src/modules/intl/intl.c`.
- `maid test_intl_rust` runs the Rust differential tests in
  `src/rust/src/intl/tests.rs`. They compare the hand-written fast paths (the
  ASCII collation ranks used by `src/modules/intl/collator.c` and the numeric
  date writer) against ICU4X on random inputs; run them after touching either.

### Sandbox changes in `src/sandbox/` or `src/rust/src/sandbox/`

- Device and protocol logic has Rust unit tests in
  `src/rust/src/sandbox/tests/`; run them with `cargo test --features sandbox`
  from `src/rust` using the toolchain cached under `.cache/rust/`.
- The C device tests live in `tests/sandbox/*.c` and build as the
  `test-sandbox-*` Meson targets under `build/meson/tests/`.
- The boot tests are `tests/sandbox/*.js`, run as
  `./build/ant tests/sandbox/<name>.js`. They boot a real VM, so they need a
  hypervisor and a guest image; `ANT_SANDBOX_IMAGE` and `ANT_SANDBOX_KERNEL`
  point them at a local image. Changes to the guest side (`src/cli/daemon.c`,
  anything the guest binary runs) need an image rebuilt from the same tree.
- `ANT_SANDBOX_NET_DROP=<n>` drops every nth frame sent to the guest; the
  packet-loss boot test relies on it.

### Build or toolchain changes

- Re-run the affected Meson flow (`maid setup`, `maid reconfigure`, or
  `maid build`).
- Validate any new repo-knowledge or workflow checks locally with
  `ant run knowledge` and `ant run structure`.

### Documentation only

- Run `ant run preflight` and any documentation checks it recommends.
- Check links in edited plans as well; `ant run knowledge` checks the core
  entrypoints, not every archived document.
- Runtime builds and spec runs are unnecessary when only documentation changes.

## Performance Comparisons

- Pin baseline and candidate binaries and alternate their run order on the same
  host. Check identical work and output before comparing timings.
- Verify child processes use the intended binary, including benchmark runners
  and commands that resolve executables through `PATH`.
- Match build configuration and PGO conditions. Stale or discarded profile
  counts can change unrelated hot code; separate that effect from the source
  change before claiming a regression or improvement.
- Use whole-run counters to test a suspected mechanism. A short profile sample
  or a synthetic microbenchmark does not establish a whole-program speedup.
- Record the tested revision, configuration, workload, result, and limits in
  the relevant plan. Old suite counts, host timings, and temporary binary paths
  are historical evidence, not current acceptance thresholds.

## Notes

- Keep new tests close to the behavior they protect so future agent runs can
  discover the expected pattern quickly.
- In sandboxed agent sessions, builds and broad validation commands such as
  `maid build`, or `./build/ant examples/spec/run.js --all` may need broader system access.
  Pause and get explicit user approval before retrying them with sandbox
  escalation.
- In sandboxed agent sessions, `./build/ant examples/spec/run.js --all` can fail
  in the `fetch` spec because outbound network access is blocked. Treat that as
  an expected sandbox limitation, and prefer targeted spec files when the
  change does not need networked coverage.
- If the right validation is expensive or unavailable, say so in the change
  description.

## Browser tests

`tests/browser/vite_hmr.mjs` starts a Vite dev server on Ant, opens it in
headless Chrome, and checks that edits arrive over the hot reload WebSocket
without a page reload. It is off by default because it needs Chrome and
installed dependencies:

```sh
(cd tests/browser/vite-hmr && ../../../build/ant install)
./build/ant tests/harness/run.js browser
```

Set `CHROME` to use a specific browser. Set `BROWSER_TEST_OUT` to a directory
to save logs and a screenshot on failure.

## test262

`tools/test262/run.sh <ant-binary> <results.json>` runs the full test262 suite.
It fetches a pinned test262 revision and a pinned copy of the
`ivankra/javascript-zoo` runner into `.cache/test262/`, applies
`tools/test262/harness.patch`, and installs `tools/test262/prelude.js` as Ant's
`$262` host object. Arguments after the output path are passed to the runner,
so `tools/test262/run.sh build/ant out.json test/built-ins/RegExp` runs one
directory. A full run takes several minutes and needs network access the first
time.

`./build/ant tools/test262/compare.mjs <results.json> [previous.json]` prints
the pass rates and, when a previous results file is given, lists the tests
that passed there and fail now. It exits 1 when there is one. A test that
passed before and did not run now counts as failing when both files come from
the same test262 revision.

The `test262` workflow runs the suite weekly and on demand against a Linux
arm64 build, uploads the results file, and writes that comparison against the
last successful run's uploaded results to the job summary. A newly failing
test fails the run, and keeps failing it until the test passes again, because
a failed run never becomes the baseline.

The build job passes only the Ant executable to the test job. Cleanup deletes
that artifact even if the suite fails and keeps `test262-results`. To retry
after cleanup, rerun all jobs so the build job supplies a fresh executable.

## Verifying operand-stack depth

The bytecode compiler computes each function's maximum operand depth from
the `n_pop` / `n_push` columns of `OP_DEF` in `include/silver/opcode.h`. A
wrong row, or an emitter that leaves a loop unbalanced, makes the analysis
reject the function; the release binary then logs
`jit: operand depth analysis failed` under `ANT_DEBUG=dump/vm:op-warn` and
falls back to a generous bound. `tools/check_stack_depth.sh` runs the spec
suite, the runtime tests and the JIT examples that way and fails if any
function is rejected:

```console
$ tools/check_stack_depth.sh            # uses ./build/ant
$ tools/check_stack_depth.sh /path/ant  # or another binary
```

Run it after touching `include/silver/opcode.h`, an interpreter handler in
`src/silver/ops/`, or the loop/try emitters in `src/silver/compiler/loop.c`
and `src/silver/compiler/stmt.c`.
