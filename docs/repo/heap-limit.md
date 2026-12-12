# Heap Limit

Status: active
Last reviewed: 2026-12-12
Owner: theMackabu

An isolate can be given a cap on the memory it keeps live. This page covers how
to set it, what it counts, what happens when it is exceeded, and four
behaviours that differ from "exceed N bytes, stop at once".

For the collector-side invariants, see the Heap Limit section of
[runtime-invariants.md](runtime-invariants.md).

## Setting a limit

| Where          | How                                             | Unit  |
| -------------- | ----------------------------------------------- | ----- |
| Embedding ABI  | `heap_limit` in `ant_embed_options_t`           | bytes |
| `ant` CLI      | `--max-old-space-size <MiB>` (or `=<MiB>`)      | MiB   |

Zero, or leaving the option out, means no limit. Each package under
[packages/embedding](../../packages/embedding/README.md) exposes the embed
option in its own isolate options.

Ant has no V8-style old space. The CLI flag keeps the Node name for
compatibility and means the total heap limit described here.
`v8.getHeapStatistics().heap_size_limit` reports the limit when one is set.

## What counts

Counted:

- object cells
- array storage
- strings, ropes, symbols and bigints
- array buffer contents

Not counted:

- bytecode and compiled code
- closures and shapes
- memory the host allocates itself

## What happens at the limit

When the running estimate reaches the limit, a full collection runs. The
isolate is stopped if the heap is still over the limit afterwards, or if four
such collections in a row each leave less than 1/32 of the limit free.

| Isolate            | Result                                                                                   |
| ------------------ | ---------------------------------------------------------------------------------------- |
| Embed, with a limit | The script unwinds past every `try`. The outermost call fails with an error whose `code` is `ERR_HEAP_LIMIT_EXCEEDED`, and `Ant_Embed_IsInterrupt` is true for it. The isolate stays usable and can be destroyed normally. |
| CLI                | The process prints `FATAL ERROR: Reached heap limit of N MiB - JavaScript heap out of memory` and exits with status 134. |

## Behaviours to know about

### 1. A limited embed isolate runs without the optimising JIT tier

Stopping a script without ending the process means unwinding it while it
runs. Running code does that by checking an interrupt flag at intervals. The
interpreter and the template JIT make those checks; the optimising tier does
not, so it is turned off for any isolate that can be interrupted. A heap limit
makes an embed isolate interruptible, so hot code in it runs slower than in an
unlimited isolate.

The CLI makes the opposite trade. It keeps the optimising tier, and so cannot
unwind; it exits instead.

### 2. One large allocation can overshoot the limit

The limit is checked where the collector already decides whether to run, and
on string allocation. It is not checked on every allocation. Ordinary growth
is caught closely, because the collector's triggers are tightened to the room
that remains.

A single large allocation is the exception. In an isolate limited to 128 MiB,
`new ArrayBuffer(1 << 30)` succeeds, and the isolate is stopped at the next
check. Peak memory can exceed the limit by the size of one allocation for a
short time.

### 3. A script that stays just under the limit is stopped too

A script that holds, say, 127 MiB live under a 128 MiB limit and keeps creating
short-lived garbage would trigger a full collection for every 1 MiB it
allocates and spend most of its time collecting. To prevent that, a forced
collection that leaves less than 1/32 of the limit free counts as ineffective,
and four ineffective collections in a row stop the isolate as if it had
exceeded the limit. The count resets as soon as the heap drops back below that
margin.

In practice a heap that stays within about 3% of the limit is treated as over
it: 124 MiB for a 128 MiB limit. A brief spike into that margin is allowed.

### 4. Workers and child isolates are not covered by the CLI flag

`--max-old-space-size` applies to the main isolate. A `Worker`, or an isolate
created from script, gets no limit from it, so the process can use more than
the flag's value in total. A worker's `resourceLimits` option sizes that
worker's object arena and does not use this limit.

## Using it for untrusted scripts

Item 2 means the limit bounds steady growth, not peak memory at every
instant. A host that runs untrusted code should pair it with an interrupt
timeout, and with an operating-system limit if peak memory must be strict.

## Tests

- Embedding: `TestHeapLimit` and `TestHeapLimitThrash` in
  [tests/test_embed.c](../../tests/test_embed.c), run with
  `meson test -C build embed`.
- CLI: [tests/test_max_old_space_size.cjs](../../tests/test_max_old_space_size.cjs).
