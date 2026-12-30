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
or failed activation capture clears that job id. An older job
must not settle or detach a replacement await. Queued jobs retain the coroutine,
and each carries a nonzero 64-bit id, never reused, that `await_resume_job`
records. See the cancellation and
replacement cases in [test_error_handoffs.c](../../tests/test_error_handoffs.c).

Each await registration has one reference owner: the queued direct job or the
promise reaction's `CORO_HOLD_AWAIT`. Direct dispatch borrows its job's reference
through `Ant_Coroutine_ResumeAwaitJob` and releases it after resume returns.
It validates the job identity before directly clearing the registration.
Generic settlement transfers the detached await hold into a local reference,
or acquires one when no hold exists. Cancellation releases the detached hold
immediately. Inner resume helpers borrow the caller's reference; legacy native
wrappers acquire their own. A queued job id alone is not sufficient for
generic settlement to borrow a reference: nested draining can dispatch that job.
Direct jobs never install a promise reaction, so clearing their registration
does not scan promise handlers.

A promise stores reactions only while it is pending. Settlement queues one
trigger job that runs the stored list in registration order, and nothing appends
to that list afterwards. A registration on an already-settled promise queues its
own job at once: `.then()` and Promise adoption use a reaction job, `await` uses
the direct coroutine jobs for both fulfilment and rejection, and the
`Promise.all` fast path uses an element job. Each therefore keeps its position
relative to every other microtask. Do not append to a settled promise's handler
list or queue a trigger for it; later registrations would run with the earlier
batch and overtake jobs queued in between.

Each microtask queue is a ring buffer of fixed-size job records stored inline;
queuing a job allocates nothing unless the buffer has to double. A job's slot may
be overwritten or moved as soon as the job starts, so `process_job` copies every
field it needs before it calls out, and nothing may hold a pointer to a queued
job. The buffer is released after a drain that left it larger than its retained
capacity. Only callbacks with more than one argument own a separate allocation.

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

## Async Context Propagation

`js->async_context` is the agent's current AsyncContext mapping. It is either
`undefined` (empty) or a dense array of key/value pairs.
`Ant_AsyncContext_Extend` and `Ant_AsyncContext_Without` build new arrays.
`disable()` removes just its own pair from the current array so callbacks
sharing that mapping cannot restore a disabled store. Scopes created with
`run()` check the length as well as the identity when restoring the caller.
`AsyncContext.Variable`, `AsyncLocalStorage` and `AsyncResource`
all read and replace this one slot, so a new holder of deferred work only has
to copy the slot when the work is queued and install it when the work runs.

Holders and where they keep the captured mapping:

- A promise reaction keeps it in the fourth word of `promise_handler_t`. That
  word is a union with the awaiting coroutine pointer: tagged means mapping,
  untagged means coroutine (or a cleared waiter). Use `promise_handler_waiter`
  instead of reading `await_coro` directly.
- A coroutine keeps it in `coroutine_t.async_context`, stored at every await
  and installed when the await resumes. A generator also captures it at
  creation; `generator_resume_kind_inner` enters it for the body, saves the
  body's mapping back to the coroutine when it suspends, and leaves to the
  resumer's mapping. A queued async-generator request carries its own mapping
  in `generator_request_t.async_context`.
- A microtask job keeps it in `microtask_job.async_context`. Trigger and await
  jobs (`kind >= MT_CONTEXT_FREE_FIRST`) leave that word unwritten: do not read
  or mark it for those kinds.
- Timers, immediates and FinalizationRegistry cleanup keep their own copy.

A microtask drain installs each job's mapping without restoring in between and
puts the outer mapping back once, when the drain ends. Other callers that run
a callback under a different mapping use `Ant_AsyncContext_Enter` and
`Ant_AsyncContext_Leave`, which root the outer mapping only when it is not
empty.

Every site that stores a mapping must mark it for GC, and a store into an old
object needs a write barrier. Skip both when the mapping is `undefined`: a
barrier or mark call per empty word cost up to 2.6% on promise workloads.
Host resources capture in one of two ways.

- A long-lived resource attaches a nonempty mapping at creation with
  `Ant_AsyncContext_Attach`. Servers record the mapping at `listen()` and
  accepted sockets inherit it. A missing slot means empty for ordinary
  resources. A recorded `null` stays empty even if the caller supplies
  a fallback.
- Pending DNS, crypto and IPC requests keep the mapping directly, including
  an empty mapping. If delivery moves to a next tick, use
  `queue_next_tick_in_context` to pass the request's mapping to the job.
  Settle DNS promises in the request's mapping so an unhandled rejection
  reports the store that issued the lookup.

The outermost `Ant_AsyncContext_EnterLoop` saves the startup mapping as
`js->async_root`. This lets signals, workers and other sources without
their own mapping see stores entered at startup. `js->async_scopes` starts
at one for startup. Entering the outer loop releases that scope. The REPL
prompt and embedders between polls keep their mappings.

### Callback ownership

A host delivery owns its context. Put `ANT_HOST_CALLBACK(js, resource)`
in the callback that receives the work, before it can invoke user code.
Use `ANT_HOST_CONTEXT(js, mapping)` when a specific mapping applies, for
example a socket timeout's arming context. Both declarations restore the
caller at the end of the enclosing block, including early returns. Tracking
starts when the first mapping is built. Before then, a callback skips the
resource lookup but still opens a scope so a checkpoint between listeners
cannot reset the mapping. Cleanup checks tracking again in case user code
created the first mapping or threw after entering a store.

Ordinary native calls and synchronous events share the caller's context.
Emitters and readable pushes do not install or restore mappings. This lets
`enterWith` in a synchronous `readline.close()` listener affect its caller.
Listeners of a single event and related events such as `open` and `ready`
also share the mapping. When a helper serves both queued and inline
completion, open the scope only in the queued entry point.

The callbacks passed to `server.close()`, `exec()` and `execFile()` run as
part of the `close` event. They share the mapping with the other listeners.
An idle server records the caller's mapping at `close()`. If the server is
draining, explicitly destroying the last socket supplies the mapping instead.
Release the server's mapping before invoking listeners so a new `listen()`
inside a listener can install its own mapping.

One native callback can deliver several independent operations. Give each
worker message, port message, port close, IPC inbox item or compression
output its own scope. Local message ports use their creation mapping.
The worker's parent port uses the startup mapping.
Queued transfers adopt ports with an empty mapping. Synchronous
`receiveMessageOnPort()` adopts them in the caller's mapping. Release the
old wrapper's mapping when ownership transfers or a channel closes.
The HTTP parser captures the connection handoff mapping. Each parser step
starts there, including pipelined requests and work resumed by a response.
Freeing the parser releases that mapping even if the socket remains live.
Promise reactions and timers retain their own scheduling boundaries.

A checkpoint can settle an unscoped call after `enterWith` changes the
mapping. `Ant_AsyncContext_Settle` restores the root only outside JS and
open scopes. Explicit host scopes use `LeaveHost` to preserve the mapping
for `uncaughtException`. User-requested scopes such as `run` and `bind`
use `LeaveScope` so an escaping error belongs to their caller.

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

## Stack Walks Across Foreign Code

JS stack capture and compiled throws find JIT activations by following frame
pointers. Linux x64 and arm64 builds carry no unwind tables for C, so there is
no unwind-table fallback on those targets.
Ant's own C and all JIT code keep a frame record. Addons, libffi, libuv,
SQLite and WebAssembly code can leave any value in the frame pointer.

Register frames on the Ant side of each native integration before calling out.
The walker follows a saved frame pointer only if it advances toward the nearest
record without passing it. Otherwise it jumps to that record. Both the VM and
the JIT can call a native function directly, so its entry point owns this rule.

- Use `ANT_FOREIGN_CALL` for one C expression or `ANT_FOREIGN_CALL_SCOPE` for a
  group of calls. Both restore the previous frame automatically. The helpers
  live in [foreign_call.h](../../include/foreign_call.h).
- Invoke isolate-thread addon callbacks through `NAPI_CALL_ADDON`, including
  posted finalizers and cleanup hooks. It restores the foreign frame and
  releases temporary handles on return, including during nested calls.
  Basic and no-environment finalizers cannot enter JS. Collect unreachable
  wrapper and external finalizers without entering addons during GC, then
  dispatch them on the isolate thread through the shared idle watcher.
  Addons built with `NAPI_EXPERIMENTAL` are the exception: their wrapper and
  external finalizers run inside the collection. `env->js` is null for that
  call, and every function that takes a full `napi_env` must check it with
  `Napi_EnvMissing`, which aborts. Functions that take a `node_api_basic_env`
  reach the isolate through `env->state->js` and must not touch the JS heap.
  On minor collections, inspect only wrappers and externals registered since
  the previous collection. Teardown dispatches remaining finalizers after the
  loop has drained and while the VM exists, first wrappers and externals, then
  external buffers, then instance data. Reachable external buffers are detached
  before their finalizer runs, so later JS cannot read released memory.
  Finalizers can enter JS and delete other references and wraps.
  Async work executors run on a worker thread and must leave the isolate's
  frame list alone. The C++ entry template, host loader dispatch and FFI
  invocation provide their own scopes.
- Each loaded addon has its own `napi_env` with its instance data, last error,
  pending exception and file name. Wraps, externals, handles, queues and hooks
  live in the isolate's shared `ant_napi_state_t`. Every shared entry records
  the environment that created it and passes that one to its callback.
  Instance data is finalized newest addon first.
- During normal dispatch, a finalizer that posts more work schedules it for
  the next loop turn.
  Once `Ant_Destroy` starts, reject new posts, work, cleanup hooks and
  thread-safe functions with `napi_closing`. Run accepted posts before
  addon cleanup hooks and VM teardown.
- Cancel queued N-API work and let cleanup hooks signal running workers.
  Keep the VM and environment alive through all completions, including
  cancellations. An async cleanup hook finishes when the addon removes it.
  Route completion through libuv so a worker can wake the owner even just
  before polling. Only the owner unlinks and frees a started hook.
  A borrowed loop can have unrelated requests that outlive the isolate.
- Only workers may wait for space in a thread-safe function's queue.
  The owner must remain free to drain it. Abort thread-safe functions before
  waiting for workers, but close them only once async work has completed. The
  work can still use the function, and its finalizer can free their context.
  Wake blocked producers and return undelivered payloads to the addon with a
  null environment and callback. After the loop handle closes, producers can
  acknowledge shutdown without touching the environment. Never read `env->js`
  off the isolate thread, because it is null while a finalizer runs in a
  collection. See the [N-API shutdown tests](../../tests/test_napi_shutdown.c)
  and [environment tests](../../tests/test_napi_env.cjs).
- Same-thread isolates share a native stack. Register the suspended isolate
  at each handoff in [current.c](../../src/modules/isolate/current.c), including
  calls from guest to host. Each walker sees only its own isolate's list.
- In [sqlite_api.h](../../include/modules/sqlite_api.h), classify SQLite
  operations that can call JS as `OP` or `OPTIONAL_OP`. Use `SQ_CALL` for one
  operation or `SQ_BATCH` to cover a statement loop with a single record.
  The leaf accessor has no `ops` member. The native callback job in CI
  builds with debug assertions and checks the required SQLite scope.
- c-ares can invoke query callbacks before it returns, for example on
  cancellation. Use `DNS_ARES_CALL` at these boundaries.
- Use `ant_uv_run` to drive an isolate's loop. Each run saves the foreign frame
  and the GC stack boundary on that isolate. `GC_UV_CALLBACK(handle)` lets the
  collector skip libuv frames. The handle's loop must still belong to the
  isolate. An embedder can drive its own loop directly, so a posted addon
  callback must also register its own frame. See the
  [host loop test](../../tests/test_isolate_host_loop.c).

Debug builds check stack order and require a matching scope on reentry from
SQLite and WebAssembly.

The collector also follows frame pointers to find interpreter register saves.
Compare each pointer with the last valid frame start before reading the record.
Adding the record size to an arbitrary foreign pointer can overflow.
See the [addon and FFI](../../tests/test_stack_foreign_frames.cjs),
[host loader](../../tests/test_module_loader.c),
[native module](../../tests/test_native_module.cc) and
[SQLite](../../tests/test_sqlite_api.cjs) regression tests.

An active `ANT_FOREIGN_EMBED` record keeps a nested call from clearing an
interrupt before the host callback returns. Major GC must trace all Wasm
references while **any** `ANT_FOREIGN_WASM` record is active, even under a
native callback. Decide this once when marking module roots. Skip individual
wrapper lookups when tracing the whole store. Minor GC always traces the
whole store and can scan remembered objects before visiting module roots.
The [embedding tests](../../tests/test_embed.c) exercise resolver
reentry, interrupts, and collection while nested Wasm calls hold externrefs.

The Linux crash reporter counts recursive calls with identical return addresses
against its limit. On x64 it follows intact frame records through shared
libraries. If the chain breaks before reaching Ant, a bounded scan can recover a
saved frame pointer whose record returns into Ant. A code address alone does not
establish a caller. A libc function can fault without a frame record. On x64 the
next record's return address follows a call to the missing function, so the
reporter takes the return address that lies in that function. When that call is
indirect, it accepts only a return address whose call could have entered the
faulting function, and only if that function sets up no record itself. Inside a
static binary libc and Ant share one text segment, so the call target must also
lie just before the fault. On arm64 the link register can duplicate the first
frame record, in which case that caller appears once. The Linux build flags keep
frame pointers on while removing C unwind tables. Bundled BoringSSL C++ files
also disable exceptions before removing their unwind tables. See the
[crash frame test](../../tests/test_crash_frames.c).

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

## Deletions During `for...in`

A `for...in` loop makes its list of names once and compares `js->ic.epoch` at
every step. The same epoch means that no name was deleted, so every deletion of a
property and every prototype change must advance it. `ant_shape_remove_slot()` and
`js_set_proto()` do. After a change the loop checks each remaining name.

Names that live outside the shape don't advance the epoch: array elements, typed
arrays and exotic objects. Loops over those get epoch 0, which never matches, and
check every name.

[Changes during the loop](../../tests/test_for_in_changes.cjs) covers both.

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
Free object cells through `ant_object_cell_free`, which finds the arena from the
cell's chunk, because the shape is gone by then. Change a prototype only through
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

## Heap Limit

`gc_set_heap_limit` caps the bytes an isolate may keep live: object cells,
array storage, the string, rope, symbol and bigint pools, and array buffer
contents. Code, closures, shapes and host allocations are not counted. The
limit is checked in `gc_decide` and on pool allocation from an estimate; when
the estimate reaches the limit a full major collection runs and the exact
figure decides. `GC_HEAP_LIMIT_STRIKES` such collections in a row that each
leave less than `1 / GC_HEAP_LIMIT_SLACK_DIVISOR` of the limit free also count
as exceeding it. `gc_refresh_alloc_limit` clamps the allocation triggers so the
check runs before the remaining room is used up.

An isolate over its limit stops in one of two ways. With interrupts armed
(embed isolates created with `heap_limit`) it raises a termination error with
code `ERR_HEAP_LIMIT_EXCEEDED` that script cannot catch, and stays usable once
the stack has unwound. Otherwise (`--max-old-space-size <MiB>` on the CLI) the
process prints a fatal error and exits with status 134, because compiled code
without interrupt checks cannot be unwound.

## Hash Seeding

`include/hash.h` has one hash core (a port of V8's rapidhash variant) and two
keys. `Ant_Hash_Keyed` and `Ant_Hash_KeyedValue` use the process key: a seed and three secrets
drawn from the OS random source once, in `Ant_Hash_Initialize` (`src/hash.c`),
before the first isolate exists. `Ant_Hash_Stable` uses fixed public constants
and returns the same value in every process. A keyed hash must never leave
the process (a file name, a cache tag, a value handed to JavaScript); use
`Ant_Hash_Stable` for those.

Every table that can hold attacker-chosen keys must hash with the process key:
the string intern table, `Map`/`Set`, descriptor and JSON layout caches. With a
public key an attacker can precompute keys that fall into one probe run and
turn inserts quadratic. Seed and secrets must both be secret; a random seed
with public secrets still has inputs that collide for every seed.

Use `Ant_Hash_Stable` only where the value leaves the process: on-disk cache
paths (`src/esm/remote.c`, `src/esm/registry.c`), `v8.cachedDataVersionTag()`
and `Ant.raw.hash()`. Never expose a process-keyed hash to script or write it
to disk, and never let iteration order depend on one.

`ANT_DEBUG=hash-seed:<n>` fixes the seed for reproducible runs (instruction
counts, probe-order bugs). It is a debugging knob, not a deployment setting.

## Parallel Marking

Major collections with at least 65536 live objects drain the mark stack on
helper threads (`src/gc/parallel.c`, `--gc-threads <count>` overrides the count).
Helpers only scan plain objects and arrays, claim objects with an atomic
`mark_epoch` exchange, and mark flat strings and shapes through the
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
