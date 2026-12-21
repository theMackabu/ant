# Build Ant for WebAssembly

From the root of an Ant checkout with the development environment enabled, run

```sh
direnv exec . npm --prefix packages/wasm run build
direnv exec . npm --prefix packages/wasm run examples
```

The build writes the package to `packages/wasm/dist/`. The first example prints the squares of 0 through 4.

## Toolchain

The build downloads wasi-sdk 34 and wasm-bindgen CLI 0.2.130 and checks each archive’s SHA-256 digest. To use local installations, set `WASI_SDK_PATH` to the SDK directory and `WASM_BINDGEN` to the matching CLI executable.

Clang compiles C and C++ for `wasm32-wasip1`. Rust compiles the bindings, Intl, Temporal and text encodings for `wasm32-unknown-unknown`. The linker combines them into one WebAssembly reactor with a shared wasi-libc allocator.

The build runs wasm-bindgen, then checks the module’s imports and exports against `packages/wasm/contract.json`. Each instance gets its own binding state. The reactor supplies an empty environment and output sinks. Randomness and process exit are the only WASI Preview 1 imports. A process exit raises a JavaScript exception.

## Checks

| Command from the checkout root | What it checks |
| --- | --- |
| `direnv exec . npm --prefix packages/wasm test` | Rebuild the package and run the Node.js tests |
| `direnv exec . npm pack ./packages/wasm --dry-run` | List the files npm would include in the archive |
| `direnv exec . npm --prefix packages/wasm run pack` | Write both registry tarballs to `packages/wasm/build/archives/` |

[Run the examples](../examples/README.md) · [Serve the browser build](browser.md) · [All docs](index.md)
