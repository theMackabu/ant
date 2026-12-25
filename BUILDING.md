# Building Ant

Depending on what platform or features you need, the build process may
differ. After you've built a binary, running the
test suite to confirm that the binary works as intended is a good next step.

If you can reproduce a test failure, search for it in the <br>
[Ant issue tracker](https://github.com/theMackabu/ant/issues) or file a new issue.

## Table of contents

- [Supported platforms](#supported-platforms)
  - [Platform list](#platform-list)
  - [Supported toolchains](#supported-toolchains)
  - [Official binary platforms and toolchains](#official-binary-platforms-and-toolchains)
- [Building Ant on supported platforms](#building-ant-on-supported-platforms)
  - [Prerequisites](#prerequisites)
  - [Rust toolchain](#rust-toolchain)
  - [Unix and macOS](#unix-and-macos)
    - [Unix prerequisites](#unix-prerequisites)
    - [macOS prerequisites](#macos-prerequisites)
    - [Building Ant](#building-ant-1)
    - [Installing Ant](#installing-ant)
    - [Running tests](#running-tests)
    - [Building a debug build](#building-a-debug-build)
    - [Building an ASan build](#building-an-asan-build)
    - [Speeding up frequent rebuilds when developing](#speeding-up-frequent-rebuilds-when-developing)
    - [Embedding Ant as a library](#embedding-ant-as-a-library)
    - [Troubleshooting Unix and macOS builds](#troubleshooting-unix-and-macos-builds)
  - [Windows](#windows)
    - [Windows prerequisites](#windows-prerequisites)
    - [Building Ant](#building-ant-2)
- [Meson build options](#meson-build-options)

## Supported platforms

### Platform list

Ant builds and runs on the following platforms. Official CI builds are
produced for each platform listed below.

| Operating System | Architectures | Variant    | Static | Notes                        |
| ---------------- | ------------- | ---------- | ------ | ---------------------------- |
| GNU/Linux        | x64           | glibc      | No     | Ubuntu 22.04 (CI)            |
| GNU/Linux        | aarch64       | glibc      | No     | Ubuntu 22.04 (CI)            |
| GNU/Linux        | x64           | musl       | Yes    | Alpine Edge (CI)             |
| GNU/Linux        | aarch64       | musl       | Yes    | Alpine Edge (CI)             |
| macOS            | x64           | darwin     | No     | macOS 15 (CI)                |
| macOS            | aarch64       | darwin     | No     | macOS 15 (CI)                |
| Windows          | x64           | mingw/msys | No     | MSYS2 CLANG64 toolchain (CI) |

### Supported toolchains

Ant is built with the GNU C23 standard (`-std=gnu23`) and the C `defer`
statement (`-fdefer-ts`). That needs LLVM Clang 22 or newer. GCC and Apple
Clang do not accept `-fdefer-ts` and cannot build Ant.

| Operating System | Compiler Versions                      |
| ---------------- | -------------------------------------- |
| Linux            | LLVM Clang >= 22                       |
| macOS            | LLVM Clang >= 22 (Homebrew `llvm`)     |
| Windows          | LLVM Clang >= 22 via MSYS2 (CLANG64)   |

Meson stops at configure time when the compiler does not accept `-fdefer-ts`.

### Official binary platforms and toolchains

CI binaries are produced using:

| Binary package         | Platform and Toolchain                       |
| ---------------------- | -------------------------------------------- |
| ant-linux-x64          | Ubuntu 22.04 (glibc), LLVM/Clang             |
| ant-linux-aarch64      | Ubuntu 22.04 (glibc), LLVM/Clang             |
| ant-linux-x64-musl     | Alpine Edge (musl), statically linked, Clang |
| ant-linux-aarch64-musl | Alpine Edge (musl), statically linked, Clang |
| ant-darwin-x64         | macOS 15 Intel, LLVM/Clang                   |
| ant-darwin-aarch64     | macOS 15 ARM, LLVM/Clang                     |
| ant-windows-x64        | MSYS2 CLANG64 toolchain                      |

## Building Ant on supported platforms

### Prerequisites

The following tools are required to build Ant regardless of platform:

- **C compiler**: LLVM Clang >= 22 (C23 and `-fdefer-ts`)
- **[Meson](https://mesonbuild.com/)** build system (and Ninja backend)
- **[CMake](https://cmake.org/)** (for the tlsuv subproject)
- **pkg-config**
- **Node.js** >= 22 and **npm** (runs the build scripts under `meson/` and generates bundled JavaScript
  sources at build time)
- **Git**

Dependencies are vendored as Meson subprojects under `vendor/`
and are fetched automatically:

- Ada URL 4.0.0
- aklomp-base64 0.5.3
- argtable3 3.3.1
- BoringSSL `98ffd075a2db87093a62ca46f9e6e66e5f2f9f23` (`-Dssl=system` uses the
  system OpenSSL 3+ instead)
- c-ares 1.34.9
- crprintf `d396ba00998fc4c99283e9fd30b27ed2ccf58291`
- double-conversion 3.4.0
- dragonbox 1.1.3
- google-brotli 1.2.1
- libffi 3.8.0
- libuv 1.53.0
- llhttp 9.4.3
- mimalloc 3.6.1 (optional runtime allocator, `-Dallocator=mimalloc`)
- MIR `f7837cb110ae56faf3fc585358f6ced4afce6c99` (themackabu/mir)
- PCRE2 10.49
- Skim `bab20e35f0e6903614ce642f86c45e115c348b71`
- temporal_capi 0.2.6
- tlsuv 0.46.2
- Unicode Character Database 18.0.0
- upm 1.5.1
- utf8proc 2.12.0
- uthash 2.4.0
- uuidv7-h `9ae44fec0eb2843d5230caac484b0388c93b836b`
- Silverfir-nano `0.7.0` from the `theMackabu/silverfir-ant` fork (JIT, guard pages and WASI Preview 1)
- yyjson 0.13.0
- zlib-ng 2.3.3

### Rust toolchain

Ant's Rust code builds into one static library, `src/rust` (crate `ant-rust`),
so everything shares a single size-optimized standard library. It carries:

- the native WebAssembly engine (Silverfir-nano with JIT and WASI Preview 1).
  The fork preserves import and export order and exposes the shared
  memory, table, global and tag state used by the JavaScript bindings.
  The Rust build generates `silverfir.h` from `src/rust/src/wasm` with
  `cbindgen` for both native binaries, including builds with the sandbox disabled.
- the Temporal API (`temporal_capi` 0.2.6 and `temporal_rs` 0.2.6)
- the legacy `TextDecoder` encodings (`encoding_c` and `encoding_rs`)
- `Intl`, on ICU4X 2.2 components with compressed English locale data
  (`src/rust/src/intl`)
- the sandbox device models in `src/rust/src/sandbox`: virtio devices, PCI
  routing, NAT and the 9p server

Temporal and the encodings are enabled by default. The sandbox code is built
on Linux and Apple Silicon macOS, where the sandbox VM backend exists. The C
backends call it through `ant_sandbox_devices.h`, which the crate's build
script generates with `cbindgen`. Windows builds have no sandbox: there is no
`ant:sandbox` module and no `ant sandbox` command. `-Dsandbox=disabled` builds
any other target the same way.

`-Dwasm=disabled` leaves out WebAssembly: there is no `WebAssembly` global and
no `process.versions.silverfir`. Silverfir-nano is not compiled, but while other
Rust features are on it is still fetched, because Cargo needs its manifest to
check the lock file.

`-Djit=disabled` leaves out everything that generates machine code at run time:
Silver's JIT with MIR, the JIT in PCRE2, and the one in Silverfir-nano.
JavaScript, regular expressions and WebAssembly are then interpreted, which is
much slower. On Linux x64 such a build maps no executable memory besides the
program and its libraries, `ant:ffi` callbacks included
(`meson test -C build no-executable-memory`); other platforms are unchecked.
WebAssembly has these limits without the JIT:

- No SIMD. `WebAssembly.validate()` returns `false` for such a module and
  compiling it throws a `CompileError`, so code that detects SIMD first uses
  its fallback.
- No garbage-collected objects (`struct`, `array`, `i31`). Such a module fails
  with a `LinkError` when it is instantiated; `WebAssembly.validate()` still
  accepts it.
- WebAssembly calls nest at most 4,096 levels deep, also when they go through
  JavaScript. A program that recurses deeper gets a `RuntimeError`.

It needs a Silverfir-nano that builds without its JIT; Meson stops with an
error when the one in `vendor/` does not. `-Dwasm=disabled` lifts that need.

Rust is not a local build prerequisite. On the first build, `meson/rust.mjs`
installs the pinned `nightly-2026-12-25` toolchain and its `rust-src`
component into `.cache/rust/`, then builds the locked dependency graph. The
cache is outside the Meson build directory, so it survives a clean
build-directory setup.

The Rust static library is built with a size-optimized standard library. Unix
builds read the host IANA time-zone database through the filesystem provider;
Windows builds embed the time-zone database. No system `rustc`, Cargo, or
rustup installation is used.

For the Wasm package, Rust targets `wasm32-unknown-unknown` to generate
bindings with wasm-bindgen. C and C++ target `wasm32-wasip1`. See the
[Wasm build instructions](packages/wasm/docs/build.md) for tool versions.

For native builds, the Rust bootstrap and compilation target follow the configured C compiler's
ABI. Alpine builds use the matching musl toolchain, and MSYS2/MinGW builds use
the Windows GNU toolchain. CI preserves the ABI-specific Rustup, Cargo, and
build caches between runs; local builds reuse the same data from
`.cache/rust/`.

The first build therefore needs network access to download the pinned
toolchain and Cargo dependencies. Without `encoding_rs`, `TextDecoder` supports
UTF-8, UTF-16, windows-1252, and ISO-8859-2 only. To build without the Rust
dependencies, configure Meson with:

```bash
meson setup build -Dtemporal=disabled -Dencoding_rs=disabled -Dintl=disabled \
  -Dwasm=disabled -Dsandbox=disabled
```

Without `intl` there is no `Intl` global, and the `toLocale*` methods fall back
to locale-independent output. With `intl` but without `temporal`,
`Intl.DateTimeFormat` only knows UTC and fixed-offset time zones.

With `intl` enabled, the Rust build script generates English ICU4X blobs
for the markers in `src/rust/src/intl/markers.rs` and compresses them with
Brotli in Cargo's build output directory. Ant decompresses each group on
first use and shares the decoded records across isolates.

The first build downloads and verifies the three upstream archives pinned
in `src/rust/intl/sources.json` and caches them under `.cache/intl-sources/`.
For an offline build, set `ANT_INTL_SOURCE_DIR` to a directory containing
`cldr.zip`, `icuexport.zip` and `tzdb.tar.gz` with the listed checksums.
The Nix package supplies these files as fixed inputs.

On Linux and Apple Silicon macOS the Rust toolchain is still used for the
sandbox code; other targets then build without Rust at all.

Nix builds provide the same pinned toolchain and Cargo dependency set as
fixed Nix inputs. They invoke the Rust build in offline mode, so the Ant
derivation does not need network access. After changing vendor wraps or patches,
stage new files with `git add` and run `./packages/nix/update-vendor-hashes.js`

### Unix and macOS

#### Unix prerequisites

Installation via package manager:

- Ubuntu/Debian:

  ```bash
  sudo apt-get install python3 python3-pip ninja-build cmake \
    pkg-config nodejs npm
  pip3 install meson
  ```

  Install Clang 22 or newer from [apt.llvm.org](https://apt.llvm.org/) and
  configure with it:

  ```bash
  CC=clang-23 CXX=clang++-23 meson setup build
  ```

- Fedora:

  ```bash
  sudo dnf install python3 clang lld llvm ninja-build cmake pkgconf \
    nodejs npm
  pip3 install meson
  ```

- Alpine (musl):
  ```sh
  apk add clang lld llvm meson ninja cmake pkgconf nodejs npm \
    musl-dev \
    util-linux-dev util-linux-static linux-headers libunwind-dev libunwind-static
  ```

#### macOS prerequisites

- Xcode Command Line Tools (provides the SDK and linker):

  ```bash
  xcode-select --install
  ```

- Install the compiler and remaining tools via [Homebrew](https://brew.sh):

  ```bash
  brew install meson ninja llvm node
  ```

  Apple Clang cannot build Ant; configure with Homebrew's LLVM:

  ```bash
  CC="$(brew --prefix llvm)/bin/clang" CXX="$(brew --prefix llvm)/bin/clang++" meson setup build
  ```

#### Building Ant

> [!IMPORTANT]
> If the path to your build directory contains a space, the build will likely
> fail.

To build Ant:

```bash
meson subprojects download
meson setup build
meson compile -C build
```

Meson runs `npm ci` in `src/tools` automatically before generating the bundled
JavaScript headers; no separate npm install step is needed.

Alternatively, if you have [maid](https://github.com/exact-labs/maid) installed, <br>
you can use the task runner:

```bash
maid setup       # downloads subprojects + configures with ccache and lld
maid build       # compiles
maid run <file>  # builds and runs a JS file
```

> [!TIP]
> `maid setup` automatically configures ccache and lld for faster builds.
> Use `maid run <file>` during development to build and execute in one step.

To verify the build:

```bash
./build/ant --version
./build/ant -e "console.log('Hello from Ant ' + Ant.version)"
```

Ant versions are generated as `major.minor.build.patch`. The
`meson/ant.version` file defines the numeric release fields:

```ini
major=12
minor=0
patch=2
```

Meson fills the `build` field with the short git hash, so a build from
`64324a91...` reports `12.0.64324a91.2`. The Meson `build_timestamp` option is
still embedded as `ANT_BUILD_TIMESTAMP` and shown by `ant --version`; it is not
part of the version string.

#### Installing Ant

You can install the built binary using:

```bash
maid install
```

This rebuilds `ant` and `ant-runtime` with the full hash of the current commit.
It copies the runtime to `~/.ant/cache/compile/<commit>/ant-runtime`, where
`ant compile` can find the matching revision. The CLI is copied to the
directory of an existing `ant` installation, or falls back to `~/.ant/bin/`.
The command also creates an `antx` symlink.

Alternatively, copy the binary manually:

```bash
cp ./build/ant /usr/local/bin/ant
```

#### Running tests

To run a single test:

```bash
./build/ant tests/test_async.cjs
```

To run the spec suite:

```bash
./build/ant examples/spec/run.js
```

> [!NOTE]
> Remember to recompile with `meson compile -C build` (or `maid build`)
> between test runs if you change code in the `src/` directory.

#### Building a debug build

A debug build disables optimizations and LTO, and preserves debug symbols:

```bash
meson subprojects download
CC="ccache $(which clang)" \
  meson setup build --wipe --buildtype=debug \
  -Doptimization=0 -Db_lto=false -Dstrip=false -Db_lundef=false -Dunity=off
meson compile -C build
```

Or with maid:

```bash
maid debug
maid build
```

When using the debug build, core dumps will be generated in case of crashes.
Use `lldb` or `gdb` with the debug binary to inspect them:

```bash
lldb ./build/ant core.ant
(lldb) bt
```

#### Building an ASan build

[ASan](https://github.com/google/sanitizers) can help detect memory bugs.

> [!WARNING]
> ASan builds are significantly slower than release builds. The debug flags
> are not required but can produce clearer stack traces when ASan detects
> an issue.

```bash
meson subprojects download
CC="ccache $(which clang)" \
  meson setup build --wipe \
  -Db_sanitize=address -Doptimization=0 -Db_lto=false -Dstrip=false -Db_lundef=false
meson compile -C build
```

Or with maid:

```bash
maid asan
maid build
```

Then run tests against the ASan build:

```bash
./build/ant tests/test_gc.js
```

#### Speeding up frequent rebuilds when developing

If you plan to frequently rebuild Ant, installing `ccache` can greatly
reduce build times. The `maid setup` task configures ccache automatically.

> [!TIP]
> Using both `ccache` and `lld` together provides the best rebuild
> performance. `ccache` caches compilation, while `lld` speeds up linking
> (which cannot be cached).

On GNU/Linux:

```bash
sudo apt install ccache
export CC="ccache gcc"    # add to your .profile
```

On macOS:

```bash
brew install ccache
export CC="ccache cc"     # add to ~/.zshrc
```

Using `lld` as the linker also speeds up link times:

```bash
export CC_LD="$(which ld64.lld)"  # macOS with brew llvm
# or
export CC_LD="$(which lld)"       # Linux
```

> [!NOTE]
> LTO is enabled by default with 8 threads (`b_lto=true`,
> `b_lto_threads=8`). Disable it with `-Db_lto=false` for faster iteration
> during development.

#### Profile-guided optimization

Release builds automatically use LLVM PGO data when a matching profile exists
at `meson/pgo/profiles/ant-<platform>-<cpu>.profdata` and the C/C++ compiler is
Clang-compatible. Linux platform names include the libc so glibc and musl
builds use separate profiles, such as `ant-linux-glibc-x86_64.profdata` and
`ant-linux-musl-aarch64.profdata`. macOS ARM64 uses
`ant-darwin-aarch64.profdata`.

Linux AArch64 builds target the portable ARMv8-A baseline and use outlined
atomics, selecting LSE instructions at runtime when the host supports them.

To regenerate the profile and produce a final PGO build:

```bash
./meson/pgo/build.sh
```

The script uses the current shell toolchain for profile generation and the
final optimized build. Use the same toolchain to consume the generated profile.

PGO can also be controlled explicitly with Meson:

```bash
meson setup build -Dpgo=enabled   # require a matching profile
meson setup build -Dpgo=disabled  # ignore checked-in profiles
```

Use `-Dpgo_profile=/path/to/profile.profdata` with `-Dpgo=enabled` to consume
a separate profile without replacing the platform profile. Relative paths
resolve from the source root.

#### Embedding Ant as a library

The `embed` target packages the engine for C, C++, Rust and Zig hosts from any
configured build tree. Use a separate tree with LTO off, so the archive holds
native objects instead of LLVM bitcode:

```bash
meson setup build-embed -Db_lto=false
meson compile -C build-embed embed
./build-embed/embed-example
```

`build-embed/libant` then contains:

- `lib/libant.a`: the engine plus every vendored dependency and the Rust
  staticlib, merged into one archive. The Rust runtime's unmangled
  `rust_eh_personality` is renamed during the merge, so the archive also links
  into Rust hosts.
- `include/ant.h` and `include/ant/...`: the headers, namespaced. Include
  `<ant/embed.h>` for the embedding ABI described below, or `<ant.h>` plus
  `<ant/modules/timer.h>` and similar for the engine's internal API.
- `lib/pkgconfig/libant.pc`: the include path, required defines and system
  libraries. Point `PKG_CONFIG_PATH` at `build-embed/libant/lib/pkgconfig`.
- `lib/libant.json`: the same link facts as data (archive, defines, system
  libraries, frameworks, C++ runtime, target). The Rust and Zig packages read
  it instead of parsing the `.pc` file.
- `lib/cmake/ant/AntConfig.cmake`: an imported `ant::ant` target for CMake.

Link with a C++ driver (`clang++`), since parts of the engine are C++. The
archive list and headers come from the build itself, so new dependencies and
headers need no packaging changes.

##### The embedding ABI

`include/embed.h` (`<ant/embed.h>` in the package) is the supported surface for
hosts. It has no macros, inline functions or struct access, so it binds cleanly
from other languages:

- Values are opaque 64-bit `ant_value_t`s; build and inspect them through
  `Ant_Embed_*` functions.
- Fallible calls return `bool` and take a trailing `ant_value_t *out`: `true`
  stores the result, `false` stores the thrown value and leaves no exception
  pending.
- `Ant_Embed_Create(NULL)` initializes a full isolate and uses the calling
  thread's stack top as the conservative-scan base, so the isolate can be used
  from any frame of that thread. `ANT_EMBED_BARE` creates a sealed isolate
  whose imports go through `Ant_Embed_SetModuleLoader`.
- The collector scans the native stack, so values in locals are safe. Values
  stored anywhere else must be rooted with `Ant_Embed_Retain` and released with
  `Ant_Embed_Release`.
- Host functions and externals take a `finalize` callback that runs when the
  object is collected or the isolate is destroyed. It may call
  `Ant_Embed_Release` and nothing else on the isolate.
- An isolate belongs to the thread that created it.

`examples/embed/embed.c` is the reference C host, built from the packaged files
alone, and `tests/test_embed.c` covers the ABI (`meson test -C build embed`).

##### Language packages

`packages/embedding/` holds wrappers over that ABI. Each one finds the package
through `ANT_EMBED_DIR` (the `libant` directory above):

| Package                    | What it is                                              |
| -------------------------- | ------------------------------------------------------- |
| `packages/embedding/rust`  | `ant-sys` (raw bindings) and `ant` (safe API) crates    |
| `packages/embedding/zig`   | `ant` Zig module with a `build.zig` that links `libant` |
| `packages/embedding/cxx`   | Header-only `ant.hpp` and a CMake `ant::cxx` target     |

When `cargo`, `zig` or `cmake` is on `PATH` and LTO is off, the `embed` target
also builds each package's example as `build-embed/embed-example-rust`,
`embed-example-zig` and `embed-example-cxx`. Run a package's own tests against
the fresh archive with:

```bash
meson compile -C build-embed embed-check-rust
meson compile -C build-embed embed-check-zig
meson compile -C build-embed embed-check-cxx
```

#### Troubleshooting Unix and macOS builds

Stale builds can sometimes result in errors. Clean the build directory and
reconfigure:

```bash
rm -rf build
meson setup build
meson compile -C build
```

If you encounter "file not found" errors for vendored dependencies:

```bash
meson subprojects download
```

If the build runs out of memory, reduce parallelism:

```bash
meson compile -C build -j2
```

### Windows

#### Windows prerequisites

Ant on Windows is built using the MSYS2 CLANG64 toolchain.

> [!IMPORTANT]
> Native MSVC builds are not currently supported, and the MINGW64 (GCC)
> environment cannot build Ant. You must use the MSYS2 CLANG64 environment.

1. Install [MSYS2](https://www.msys2.org/)
2. Open the **CLANG64** shell and install dependencies:
   ```bash
   pacman -S mingw-w64-clang-x86_64-clang mingw-w64-clang-x86_64-llvm-tools \
     mingw-w64-clang-x86_64-lld mingw-w64-clang-x86_64-pkgconf \
     mingw-w64-clang-x86_64-meson mingw-w64-clang-x86_64-ninja \
     mingw-w64-clang-x86_64-cmake mingw-w64-clang-x86_64-nodejs git
   ```

#### Building Ant

From the MSYS2 CLANG64 shell:

```bash
git clone https://github.com/theMackabu/ant.git
cd ant
meson subprojects download
meson setup build -Dc_std=gnu2x
meson compile -C build
```

> [!NOTE]
> Windows builds use `-Dc_std=gnu2x` instead of `gnu23` due to MinGW
> toolchain compatibility.

To verify:

```bash
./build/ant.exe --version
```

## Meson build options

Configure options are set via `meson setup` or `meson configure`:

| Option              | Type    | Default    | Description                                              |
| ------------------- | ------- | ---------- | -------------------------------------------------------- |
| `allocator`         | combo   | `system`   | Runtime malloc implementation (`system`, `mimalloc`)     |
| `static_link`       | boolean | `false`    | Statically link the final binary                         |
| `ssl`               | combo   | `bundled`  | `bundled` BoringSSL or `system` OpenSSL 3+ (pkg-config)  |
| `sqlite`            | combo   | `auto`     | `system` library, `bundled`, or `disabled` `node:sqlite` |
| `temporal`          | feature | `enabled`  | Build the Temporal API using the hermetic Rust toolchain |
| `intl`              | feature | `enabled`  | Build `Intl` on ICU4X with English locale data           |
| `pgo`               | feature | `auto`     | Use matching `meson/pgo/profiles/*.profdata` profiles    |
| `pgo_profile`       | string  | (empty)    | Override the merged LLVM profile path                    |
| `runtime_binary`    | feature | `auto`     | Tooling-free `ant-runtime` used by `ant compile`         |
| `sandbox`           | feature | `auto`     | MicroVM sandbox (`ant sandbox`, `ant:sandbox`)           |
| `build_timestamp`   | string  | (auto)     | Embedded build timestamp metadata                        |
| `deps_prefix_cmake` | string  | (empty)    | Prefix path for cmake dependency lookup                  |

Standard Meson built-in options used by Ant:

| Option          | Default   | Description                       |
| --------------- | --------- | --------------------------------- |
| `buildtype`     | `release` | Build type (release, debug, etc.) |
| `optimization`  | `3`       | Optimization level (0-3)          |
| `c_std`         | `gnu23`   | C language standard               |
| `b_lto`         | `true`    | Link-time optimization            |
| `b_lto_threads` | `8`       | LTO parallelism                   |
| `strip`         | `true`    | Strip debug symbols from binary   |
| `b_sanitize`    | `none`    | Sanitizer (e.g. `address`)        |

Example:

```bash
meson setup build -Dstatic_link=true --prefer-static
meson setup build-mimalloc -Dallocator=mimalloc
```
