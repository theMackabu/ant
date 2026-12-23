# API reference

Import `Ant`, `AntTimeoutError` and `AntDisposedError` from `@antjs.org/wasm`. The package includes TypeScript declarations in `dist/index.d.ts`.

## `Ant.create(options?)`

Returns a promise for a new instance. The loader compiles the Wasm module once and gives each instance its own memory, globals and host functions.

| Option | Default | Description |
| --- | --- | --- |
| `globals` | `{}` | Initial [values and synchronous host functions](values.md) available to guest code. |
| `memoryLimit` | 128 MiB | Maximum WebAssembly memory in bytes. Use a multiple of 65,536 between 32 MiB and 2 GiB, inclusive. |
| `timeout` | `0` | Deadline for each evaluation in milliseconds. Use an integer from 0 through 4,294,967,295. Zero disables the deadline. |

```js
import { Ant, AntTimeoutError } from '@antjs.org/wasm';

const ant = await Ant.create({
  memoryLimit: 64 * 1024 * 1024,
  timeout: 100
});

try {
  await ant.eval('while (true) {}');
} catch (error) {
  if (!(error instanceof AntTimeoutError)) throw error;
  console.log(error.message);
} finally {
  ant.dispose();
}
```

The host catches `AntTimeoutError` and prints `Execution timed out`. A guest `try`/`catch` cannot swallow the timeout. A synchronous host function runs until it returns. Use a [worker](browser.md#run-in-a-worker) if the page needs to stay responsive during the call.

## `ant.eval(source)`

Evaluates a JavaScript string and returns a promise for its completion value. Globals persist across calls. The guest runs [pending microtasks](runtime.md#promises-and-microtasks) before the host receives the result.

A guest exception rejects the promise. The host gets the error’s name, message and stack when available. A result that cannot cross the boundary rejects with a `TypeError`. Calling `eval` recursively on the same instance also rejects.

## `ant.dispose()`

Releases the instance. Calling `dispose()` again is harmless. Calling it during evaluation throws. Later calls to `eval` reject with `AntDisposedError`.

On hosts with explicit resource management, `using ant = await Ant.create()` releases the instance when the block ends.

[Limits and errors](../examples/limits-and-errors.mjs) · [Isolated instances](../examples/isolated-runtimes.mjs) · [All docs](index.md)
