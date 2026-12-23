# Guest runtime

Silver interprets the script inside WebAssembly. The guest has no module loader, filesystem, network access, subprocesses, package manager or JIT. A [host function](values.md#host-functions) can supply data or perform work on its behalf.

## Builtins and web APIs

| Task | Available in the guest |
| --- | --- |
| Work with binary data | Typed arrays, `ArrayBuffer`, `DataView`, `Buffer` and `Atomics`. Calling `Atomics.wait()` throws. |
| Format dates and numbers | `Date`, `Intl` and `Temporal` with an embedded time zone database |
| Encode and stream data | `TextEncoder`, `TextDecoder`, web streams, compression and decompression streams |
| Prepare a request | `URL`, `URLSearchParams`, `Headers`, `Blob`, `FormData`, `Request` and `Response`. The guest can construct a request but has no `fetch()`. |
| Handle events | `Event`, `EventTarget`, `AbortController` and `AbortSignal` |
| Work with values | `Reflect`, `structuredClone`, `crypto` and `crypto.subtle` |
| Measure time and queue work | `performance` and `queueMicrotask` |

The guest has a `console`. The default loader discards its output. Return a value from the script or pass a logging function in `globals` to see it on the host.

## Promises and microtasks

The guest runs queued microtasks, promise reactions and continuations of resolved `await` expressions before each evaluation finishes. It has no timers or external asynchronous I/O.

```js
import { Ant } from '@antjs.org/wasm';

const ant = await Ant.create();

try {
  await ant.eval(`
    globalThis.answer = 0;
    Promise.resolve(21).then(n => { answer = n * 2 });
    undefined
  `);

  console.log(await ant.eval('answer'));
} finally {
  ant.dispose();
}
```

The first script ends with `undefined` so the promise stays inside the guest. The second script reads the updated global and the host prints `42`.

[Values and host functions](values.md) · [API reference](api.md) · [All docs](index.md)
