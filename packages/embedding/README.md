# Embedding Ant

Language packages for hosting the Ant JavaScript runtime inside a native
program. All of them sit on one C ABI, `<ant/embed.h>`, and link the same
prebuilt archive.

| Directory | Language | Entry point                                   |
| --------- | -------- | --------------------------------------------- |
| `rust/`   | Rust     | `ant-sys` and `ant` crates                    |
| `zig/`    | Zig 0.16 | `ant` module via `build.zig`                  |
| `cxx/`    | C++20    | header-only `ant.hpp`, CMake target `ant::cxx` |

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
`lib/cmake/ant/AntConfig.cmake`).

The `embed` target also builds each package's example next to the C one when
`cargo`, `zig` or `cmake` is installed, and `embed-check-rust`,
`embed-check-zig` and `embed-check-cxx` run each package's tests.

## What the packages share

- An isolate belongs to the thread that created it.
- A failed call hands back the thrown JavaScript value.
- Values kept outside the native stack must be rooted. The Rust and C++ `Value`
  types root themselves; Zig and C use an explicit persistent handle.
- Host functions and externals are released by the collector, or when the
  isolate is destroyed.
- A bare isolate has no module loader of its own; the host decides what every
  import resolves to.

When the ABI gains a function, add it to all three packages and to
`tests/test_embed.c` in the same change.
