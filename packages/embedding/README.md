# Embedding Ant

Language packages for hosting the Ant JavaScript runtime inside a native
program. All of them sit on one C ABI, `<ant/embed.h>`, and link the same
prebuilt archive.

| Directory | Language        | Entry point                                    | Links   |
| --------- | --------------- | ---------------------------------------------- | ------- |
| `rust/`   | Rust            | `rusty_ant_sys` and `rusty_ant` crates         | static  |
| `zig/`    | Zig 0.17        | `ant` module via `build.zig`                   | static  |
| `cxx/`    | C++20           | header-only `ant.hpp`, CMake target `ant::cxx` | static  |
| `go/`     | Go 1.24+        | cgo package `ant`                              | static  |
| `swift/`  | Swift 6         | SwiftPM library `Ant`                          | static  |
| `python/` | Python 3.9+     | `ant` package on `ctypes`                      | shared  |
| `dotnet/` | .NET            | `Ant` class library on P/Invoke                | shared  |
| `java/`   | Java 22, Kotlin | `dev.ant.embed` on the foreign function API    | shared  |
| `ruby/`   | Ruby            | `Ant` module on `fiddle`                       | shared  |
| `lua/`    | LuaJIT          | `ant.lua` on the `ffi` library                 | shared  |

C hosts use the ABI directly; see `examples/embed/embed.c`.

## Build the archive

From the repository root:

```bash
meson setup build-embed -Db_lto=false
meson compile -C build-embed embed
export ANT_EMBED_DIR=$PWD/build-embed/libant
```

Every package reads `ANT_EMBED_DIR`. The directory holds `lib/libant.a`, the
headers, and the link description (`lib/libant.json`, `lib/pkgconfig/libant.pc`,
`lib/cmake/ant/AntConfig.cmake`). On macOS and Linux it also holds a shared
library, `lib/shared/libant.dylib` or `lib/shared/libant.so`, that exports only the
`Ant_Embed_*` functions; `libant.json` names it in `shared`. The packages marked
"shared" above load it at run time.

The `embed` target also builds the example of each compiled package (Rust, Zig,
C++, Go, Swift) next to the C one when its toolchain is installed.
`embed-check-<directory>` runs one package's example and tests, for example
`meson compile -C build-embed embed-check-python`.

## What the packages share

- An isolate belongs to the thread that created it.
- A failed call hands back the thrown JavaScript value.
- Values kept outside the native stack must be rooted. Zig and C use an
  explicit persistent handle; every other package's `Value` roots itself.
- In a garbage-collected host, a value dropped on another thread is released
  the next time its isolate is used.
- Host functions and externals are released by the collector, or when the
  isolate is destroyed.
- An isolate created as interruptible can be stopped from another thread. The
  running script unwinds past every `try`, the outermost call fails with an
  interrupt error, and the isolate stays usable. This is the one call that is
  safe off the isolate's thread.
- An uncaught error never exits the host process. A host can register one
  handler per isolate that receives the rejected promise and its reason, or
  no promise and the thrown value for an error outside a promise. Handlers
  registered in JavaScript run first; with neither, the error is printed to
  standard error and the isolate carries on.
- An isolate created with a heap limit stops when its live heap exceeds that
  many bytes. The running script unwinds like an interrupt, the outermost call
  fails with an error whose `code` is `ERR_HEAP_LIMIT_EXCEEDED`, and the
  isolate stays usable. The limit counts objects, arrays, strings and array
  buffer contents, not code or memory the host allocates.
- A bare isolate has no module loader of its own; the host decides what every
  import resolves to.
- A web isolate (`ANT_EMBED_WEB`) is a bare isolate plus the web APIs that need
  no host access: `crypto`, `structuredClone`, `atob`, `btoa`, the text codecs,
  `URL`, `DOMException`, `EventTarget`, `AbortController` and the stream
  classes. Each realm of a web isolate gets its own copy of them.

## Structured diagnostics in C

`ANT_EMBED_EXCEPTION_RECORDS` opts an isolate into returning exception records
from failed operations. Keep them with `Ant_Embed_Retain` as for other values,
and use `Ant_Embed_ExceptionValue` to recover the original thrown value.
Default isolates still return the thrown value directly. A rejected promise's
`Ant_Embed_PromiseState` result is always its ordinary reason;
`Ant_Embed_PromiseException` returns its saved record when available.

`Ant_Embed_CaptureDiagnostics` accepts a record or ordinary value and returns
an owned snapshot with a message and saved frames. It executes no JavaScript,
does not read `.stack`, and does not walk a live stack after unwinding. The
snapshot survives isolate destruction. Free it with
`Ant_Embed_FreeDiagnostics`; never free individual strings or frames.
Allocation failure returns `NULL` without replacing the original exception.

Snapshots contain at most 128 frames and 64 KiB of text, with a `truncated`
flag. Lines and UTF-16 columns are one-based, or zero when unavailable. The
API respects saved `Error.stackTraceLimit` values and does not synthesize
async ancestry or promise-forwarding frames. `Ant_Embed_IsInterrupt` and
`Ant_Embed_IsHeapLimit` accept either records or ordinary values without
invoking getters.

When the ABI gains a function, add it to every package and to
`tests/test_embed.c` in the same change.
