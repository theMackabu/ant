# @antjs.org/wasm

Run JavaScript in a browser or Node.js with Ant’s Silver interpreter compiled to WebAssembly. Each instance has its own memory and globals.

With Node.js 18 or later, install the package and save the example as `counter.mjs`.

```sh
npm install @antjs.org/wasm
```

```js
import { Ant } from '@antjs.org/wasm';

const ant = await Ant.create({ globals: { count: 40 } });

try {
  console.log(await ant.eval('++count'));
  console.log(await ant.eval('++count'));
} finally {
  ant.dispose();
}
```

Run `node counter.mjs`. It prints `41` and then `42`. Create another instance to start with fresh globals.

[Run in a browser](docs/browser.md) · [Pass data and functions](docs/values.md) · [API reference](docs/api.md) · [Examples](examples/README.md) · [Build from source](docs/build.md) · [All docs](docs/index.md)
