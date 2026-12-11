# JIT And GC Invariants

Status: active
Last reviewed: 2026-09-10
Owner: theMackabu

Read the section relevant to a JIT, cache, or heap-lifetime change. These rules
were checked against current source.
Use [ARCHITECTURE.md](../../ARCHITECTURE.md) for subsystem placement and
[testing.md](testing.md) for validation scope.

## Exception Completions And Async Ownership

Native and JIT calls return one 64-bit `ant_value_t`. A `kTypeError` result
contains a GC-managed exception record with the exact thrown value and captured
stack. `js_throw` and `js_mkerr*` allocate distinct records even when they throw
the same value; forwarding an existing record preserves its identity. Local
VM catches can still handle a value without creating a return record. Undefined
is a valid payload. The preallocated emergency OOM record is
the identity exception; payload zero is reserved for bootstrap/no-isolate
allocation failures, and payload one remains the JIT interpreter-retry sentinel.
Neither sentinel is a heap reference.

The isolate's current exception is one propagation handle for legacy scalar,
boolean, and parser helpers. It does not own separate value/stack/flag state.
Initialize the slot to `undefined` before bootstrap allocations. Set/clear
operations keep it either `undefined` or an exception record, allowing the
pending-state check to compare directly with `undefined`.
`Ant_Exception_Set` must continue to normalize non-error inputs.
Use the returned record to inspect or consume a failure; `Ant_Exception_Current`
forwards scalar failure state, with an emergency OOM fallback. Root saved
handles across allocation and user-code execution, then restore the handle
with `Ant_Exception_Set`. GC traces both record fields, including after the
current handle has been cleared.

`sv_invoke_native` scopes an existing completion around a native call. A handled
inner failure leaves the caller's completion intact; an escaped failure takes
precedence. A normal native return with an unconsumed new failure becomes an
exception result. This boundary check does not unwind C cleanup or undo effects:
native code must still stop after fallible operations and settle owned resources.

Each active `finally` handler owns its saved return, throw, or jump completion.
Entering the handler moves the frame's pending completion into that handler and
clears the frame slot. Nested catches and normal nested cleanup must not erase
the saved completion. GC traces handler values in both live VMs and suspended
activations; abrupt completion discards the handlers it exits.

Queued await resumes must match the coroutine's current `await_resume_job`,
as well as `await_registered`. Clearing an await on settlement, cancellation,
or failed activation capture clears that non-owning job pointer. An older job
must not settle or detach a replacement await. Queued jobs retain the coroutine
and remain allocated until dispatch, so their addresses provide distinct
registration identities without a wrapping counter. See the cancellation and
replacement cases in [test_error_handoffs.c](../../tests/test_error_handoffs.c).

Each await registration has one reference owner: the queued direct job or the
promise reaction's `CORO_HOLD_AWAIT`. Direct dispatch borrows its job's reference
through `Ant_Coroutine_ResumeAwaitJob` and releases it after resume returns.
It validates the job identity before directly clearing the registration.
Generic settlement transfers the detached await hold into a local reference,
or acquires one when no hold exists. Cancellation releases the detached hold
immediately. Inner resume helpers borrow the caller's reference; legacy native
wrappers acquire their own. A queued job pointer alone is not sufficient for
generic settlement to borrow a reference: nested draining can dispatch that job.
Direct jobs never install a promise reaction, so clearing their registration
does not scan promise handlers.

Resume values and their error flags are arguments to the synchronous coroutine
resume helpers. The caller keeps the value rooted until resume returns: direct
jobs pin it, promise reaction batches retain the source promise, and legacy
native wrappers pin their argument. The VM's temporary resume-value field is
not a separate GC root. Do not add redundant roots to the direct-job path or
retain the last resume value in the coroutine after it suspends again.

`js_mkerr*` creates and publishes an exception record; it does not return an
ordinary Error value. `js_reject_promise` consumes exception results through
`Ant_Error_ConsumeMarker`, even when the Promise has already settled. Ordinary
rejection values never clear pending state. Consuming a record only clears
the identical current handle, so an older throw cannot erase a newer one.

Use `Ant_Error_Create` for literal messages or `Ant_Error_CreateFormatted`
for printf-style messages when constructing ordinary error values. Formatted
construction and `js_mkerr*` share a formatter that grows beyond its short-message
buffer instead of truncating. Use ordinary Error construction especially
before cleanup or user-code execution. Use `Ant_Error_CallCallback` for native
error-first callbacks that may receive a throw marker. It normalizes the first
argument without changing the caller's argument array. When converting a throw
before other cleanup, consume it explicitly with `js_take_thrown`. Do not clear
exceptions afterward: the callback may throw a new one, even the same value.
Once consumed, root the error across allocation, cleanup, or user property
access until another object owns it. Keep successful operations outside this
cleanup.

Use `Ant_Exception_Pending` to distinguish a throw from its value in scalar
helper paths; interpreted and JIT catches unwrap their returned record without
depending on current state. Iterator cleanup preserves an
existing exception over a new cleanup failure; a cleanup failure during normal
completion must still propagate.

Disposal must also track completion presence separately from its payload.
Synchronous iterator-close opcodes explicitly distinguish normal cleanup from
cleanup while preserving an existing throw. A failed Promise continuation
setup must reach its owner's rejection and cleanup path before any result is
marked handled. `Ant_Promise_Observe` provides this for internal continuations
with an owner rejection callback, queued on setup failure. Public `.then()`
semantics remain unchanged.

Stream size validation relies on `js_to_number` returning NaN when conversion
throws. Preserve that contract: the existing invalid-size branch consumes the
pending exception, keeping the additional check off successful conversions.

Node writable `done(error)` uses null and undefined to signal success. Preserve
synchronous `_write()` throws as thrown completions rather than passing their
values through `done`; otherwise a nullish throw becomes a successful write.

## JIT Fallback Must Preserve Effects

An inline fallback that calls the whole callee can run only before observable
effects. Getters, proxy traps, key coercion, stores, and calls must not execute
twice. Inline property helpers either complete without user-code effects or
bail before them; errors after an effect propagate without restarting the
callee. Resource limits such as nested-call argument capacity belong in
`jit_inlineable` before MIR emission, not in recovery after a partial body.

See [inline.c](../../src/jit/inline.c),
[glue.c](../../src/silver/glue.c), and
[inline error regressions](../../tests/test_jit_inline_call_errors.cjs).

Curried-call fusion must preserve outer-argument evaluation order. In
`X(a)(b)`, a mutable `b` is read after `X(a)` on the generic path; it cannot
be captured eagerly just because it currently resolves to a local. See
[call operations](../../src/silver/ops/calls.h) and
[fusion regressions](../../tests/test_curried_call_fusion.cjs).

## JIT Values And Entry State

Semantic facts must move, copy, and clear with their virtual-stack values.
Use `jit_value_info_t` helpers rather than updating `known_bool`, known
functions, constants, or integer ranges independently. `slot_type` describes
physical representation and has separate handling in
[values.c](../../src/jit/values.c).

Specialized numeric-local stores must preserve guards and boxed bailout
snapshots; see [emit_locals.c](../../src/jit/emit_locals.c) and
[guards.c](../../src/jit/guards.c). An incompatible OSR entry frame returns
`SV_JIT_RETRY_INTERP` without discarding valid compiled code. The
[OSR entry regression](../../tests/test_jit_osr_entry_reject.cjs) covers locals
that are still uninitialized at an earlier loop header.

The `n_pop` / `n_push` columns of `OP_DEF` in
[opcode.h](../../include/silver/opcode.h) are the authoritative operand-stack
effect of every op, including the count operand its format declares. They
feed `sv_func_t.max_stack` through `sv_op_stack_effect()` and
`sv_func_compute_max_stack()` in [finalize.c](../../src/silver/compiler/finalize.c),
which sizes the interpreter's frame reservation and the JIT virtual stack.
Change a handler's stack behaviour and the row together, then run
`tools/check_stack_depth.sh` (see [testing.md](testing.md)); it fails if the
analysis rejects any function in the test corpus. `vstack_push`
must never write past `vs.max`; it sets `overflow` and the compile is
abandoned. See [the vstack regression](../../tests/test_jit_vstack_depth.cjs).

A jump or return that leaves a `for...of` or `for await...of` must close that loop's
iterator and drop its three stack slots at the point the loop is crossed,
innermost first and before any outer finally runs; `emit_loop_exit_unwind`
retires unwind entries one at a time for this reason. Return values must survive
local-slot reuse in intervening finally blocks. Normal exhaustion only drops
the iterator record. See the [labeled-jump regression](../../tests/test_labeled_jump_for_of_close.cjs),
[return regression](../../tests/test_return_for_of_close.cjs), and
[async return regression](../../tests/test_return_for_await_close.cjs).

OSR is never refused on bytecode size alone. Each function's back-edge
threshold (`jit_osr_threshold`) is scaled by its size in
[runtime.c](../../src/jit/runtime.c); the only size ceiling is
`SV_JIT_MAX_CODE_BYTES` in `jit_is_eligible`, shared by the OSR and call
paths. Large OSR compiles use the cheap MIR context and set `jit_code_cold`. Such
code promotes itself: its prologue (`jit_setup_frame`) counts entries that
run the body and calls `jit_helper_tier_up` past `SV_JIT_THRESHOLD`, so
promotion happens on every entry path, including direct calls from other
compiled code that never touch the interpreter. The counter sits behind the
OSR entry guards so a rejected OSR entry does not count; the interpreter
retries those every OSR threshold, and counting them turned a function that
never enters compiled code into a wasted hot compile. Only code compiled with
`SV_JIT_TIER_COLD` sets
the flag, and `sv_jit_on_bailout_at` clears it. With `jit_code == NULL` it
means cold code handed a loop back for promotion
(`sv_jit_promote_pending()`, set by `jit_helper_promote_resume`): the next
OSR compile must be `SV_JIT_TIER_HOT`, and that compile is exempt from the
"no new feedback" refusal in `sv_jit_compile_tier`. See the
[regression test](../../tests/test_jit_osr_large_function.cjs).

## Inline-Cache Ownership And Invalidation

Property ICs survive minor collections. Their cached shapes require retained
references, and inherited object hits must validate prototype identity before
using a cached holder; address equality alone permits allocator-reuse bugs.
Use the ownership and guard helpers in
[property.h](../../src/silver/ops/property.h). Registered shape references are
released by `sv_ic_shape_refs_cleanup` before code-arena reset; comparison IC
fields are a different payload family and cannot be swept as property shapes.

Keep the property, raw-object-lifetime, and prototype-write epochs distinct.
Minor GC advances the raw-object epoch; ordinary `.prototype` writes use the
dedicated prototype-write epoch, while actual prototype rewiring and shape
invalidation retain their broader invalidation rules. Epoch/identity wrap must
invalidate before a reused value can pass a guard. See
[gc.c](../../src/gc/gc.c), [internal.h](../../include/internal.h), and the
[minor-GC ABA](../../tests/test_ic_minor_aba.cjs) and
[prototype-write](../../tests/test_prototype_write_epoch.cjs) regressions.

Exotic receivers reach the get IC only through `ANT_EXOTIC_KEYS_NUMERIC`
ops, whose hooks must decline every key `ant_key_may_be_numeric` rejects. The
IC reads that answer from `sv_atom_t.maybe_numeric`, set by the compiler, so
JIT helpers must receive the function's atom, never a rebuilt one. The
C admission check runs per hit; JIT snapshot, poly and mega paths reject
exotic receivers, and the generic and own-slot paths guard them whenever the
atom passes that prefilter. Static ops tables are shared and immutable; public hook
setters copy them to a heap table first.

## Watched Prototypes

Compiled code may take a value found in a prototype as a constant while the
prototype is watched ([proto_watch.h](../../include/proto_watch.h)). A watched
object has `ANT_PROTECTOR_HOLDER_WATCHED` and a shape no other object has; any
change to its slots, layout, prototype or exotic hooks must reach
`ant_proto_watch_note_change` before it happens. `ant_object_prop_set_unchecked`,
`ant_property_mutation_invalidate`, `ant_object_invalidate_guarded_absence`,
`js_set_proto` and the exotic-hook setters already do; a new writer that skips
all of them must call it. Never give another object a watched object's shape
(see `copy_adopt_shape`). Watch a holder before snapshotting its shape, or the
clone the watch makes stales the snapshot. Breaking a watch invalidates opt
code: running frames exit at their next `AssumeValid`, and template code checks
the cell at each use. See the
[watched prototype](../../tests/test_opt_watched_prototype.cjs) regression.

## Shapes Carry The Prototype

Objects have no prototype or in-object limit field: `ant_object_proto(obj)` and
`ant_object_inobj_limit(obj)` read the shape, so a checked shape is proof of both.
Change a prototype only through
`ant_object_set_proto` (or the `js_set_proto*` helpers that call it), which moves the
object to a shape for the new prototype; allocate with a known prototype through
`js_mkobj_with_proto`. Compiled allocations must use a shape whose prototype is the
object's prototype (`opt_build_set_proto` switches literal allocations to the
`ant_shape_with_proto` shape). Set a fresh object's prototype before adding
properties, or every such object gets a prototype transition. See the
[shape proto identity](../../tests/test_shape_proto_identity.cjs) and
[proto literal shape](../../tests/test_opt_proto_literal_shape.cjs) regressions.

Overflow storage has no capacity field either: its size is
`ant_object_overflow_cap_for(prop_count - limit)`, so anything that lowers
`prop_count` must shrink it (`obj_overflow_fit`), and free paths must read the
capacity before releasing the shape. Compiled add paths rely on the same rule to
decide at compile time which slots grow the array. Shape swaps must keep the
in-object limit. See the
[overflow capacity](../../tests/test_object_overflow_capacity.cjs) regression.

## Exotic Objects Have Exotic Shapes

Every object with `is_exotic` set has a shape whose exotic bit is set, so a shape
check against an ordinary shape never matches an exotic object and compiled code
skips the per-access flags load. The shape also holds the object's exotic ops
(`ant_object_exotic_ops`). Mark objects exotic only through `js_obj_set_exotic` or
`js_obj_mark_exotic`, and copy the bit and ops in any new shape-copy path. The
[exotic shapes](../../tests/test_opt_exotic_shapes.cjs) regression covers the
common cases but cannot catch a missed site, so review new ones.

## Object Arena Bitmaps

Object cells live in 8 MiB chunks whose header holds allocated, mark and
release bitmaps; the physical cell size comes from the chunk, not the shape.
The C and compiled allocators bump through a run of free cells. A refill
reserves a batch of free runs from one chunk and queues them: the first cell of
each queued run holds an `ant_object_run_t` with the next run and the run's
end, and compiled code opens the next queued run inline before it calls C.
Reserved cells have their allocated bit set, so anything that asks whether a
pointer is an object outside a collection must also reject the open and queued
runs (`ant_object_arena_contains`). The collector returns the unused tail of
the open run and every queued run before it scans roots. Only the allocated
bitmap says which cells are objects: heap walks and conservative roots must
check it, never a header field. Each chunk's `free_word` is the lowest bitmap
word that may hold a free cell; a sweep lowers it only to the first word that
freed one.

Mark bits persist across minor collections, so a marked object is old. A major
clears the marks before tracing. Marking an object also sets its generation
flag, and the write barrier records edges from old objects to young ones after
that, so a store into an object marked in this cycle needs the barrier like any
other old object.

The sweep only intersects the allocated and marked words. It reads a dead cell
only when its release bit is set, so set the bit with
`Ant_ObjectHeap_RequireRelease` whenever an object gains anything
`gc_object_release` frees: a finalizer, native data, a sidecar, overflow
properties, promise state, external array elements or a private shape. The bit
stays set until the object dies; detaching the state does not clear it.

A private shape belongs to its object. A shared shape has one GC registration
plus counted references from the transition tree, caches and compiled code; a
major drops registrations of shapes no live object marked. Small dense arrays
may keep their elements in the cell after the named slots; growth copies them
to external storage, which sets the release bit.

## Array Allocation Sites

Every `OP_ARRAY` carries an isolate-wide site id (`js->array_sites`) that holds
a hint: wide, medium, large or external storage. Arrays without a site keep
their elements in the cell only when the size is known: an exact capacity from the C array
constructors takes the smallest cell that wastes at most one slot, a minimum capacity up to twelve
takes the medium or large cell, and an array of unknown size starts in a base
cell with external storage.
While an array created at a tracked site has at most three named properties,
named slot 3 holds a sentinel-tagged link to its site, whether its elements
are inline or external. Every dense growth reads the link and raises the hint,
so never read named slot 3 of an array past `prop_count`, and set it back to
`undefined` through the normal property paths before it becomes a property.
The literal's element count seeds the hint when the function is compiled, and
the element count at creation raises it to the smallest class that fits.
Optimized code raises the hint to its element count and then reads it at
compile time. For the wide, medium and large hints it stores the link,
registers on the site, so a rise invalidates the code, and emits a patchable
check that stops a running loop. External allocations carry none of these.
Site ids are released with their function and reused. Releasing a site bumps
its generation, which the link carries, so a link from a released site is
ignored instead of training the site that reuses the id. An id whose
generation reaches the link's limit is retired instead of reused, so
generations never wrap.

## Parallel Marking

Major collections with at least 65536 live objects drain the mark stack on
helper threads (`src/gc/parallel.c`, `--gc-threads <count>` overrides the count).
Helpers only scan plain objects and arrays, load the mark word and claim a clear bit with an atomic
fetch-or, and mark flat strings and shapes through the
`_shared` variants. Everything else is handed back to the main thread between
rounds. Keep new marking work for other kinds main-thread-only unless it is
made safe for concurrent callers, and keep heap sizing driven by total marking
CPU (`parallel_cpu_ns`), not wall time, or the policy shrinks the heap. See
the [parallel marking](../../tests/test_gc_parallel_mark.cjs) regression.

## Closure And Upvalue Reachability

Lazy function-object materialization and writes into listener sidecars can
add young references to old owners. Preserve their write barriers rather than
assuming the owner will be traversed by a minor collection.

Reachable upvalue cells trace `*location` whether open or closed. Capturing,
sealing, or writing an old open cell over a young value must preserve the
remembered edge. The shared barriers in
[engine.h](../../include/silver/engine.h) own this policy; a JIT prefilter must
not reject open cells that need it. `gc_remember_upvalue` is suppressed during
object collection so finalizer-driven sealing cannot leave dangling entries.
See [objects.c](../../src/gc/objects.c) and the
[escaped-coroutine regressions](../../tests/test_arguments_escaped_coro.js).

## RegExp And Rope Allocation Lifetimes

Compiled RegExp data needs object ownership before named-group metadata
allocation can trigger GC. Cache membership alone cannot protect it across
multiple major collections. Preserve the attachment/error-path reference
handling in [compile.c](../../src/modules/regex/compile.c), covered by the
[result regressions](../../tests/test_regexp_result_batch.cjs).

Rope mark-table allocation failure must still allow collection to progress.
A failed minor retries as a major; a major without metadata conservatively
roots initialized rope-pool contents while collecting ordinary objects and
retaining required rope blocks. Merely skipping collection or retaining blocks
without tracing their values is unsafe. See
[ropes.c](../../src/gc/ropes.c) and [gc.c](../../src/gc/gc.c).
