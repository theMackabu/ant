# Run the examples

Each example imports the loader from `../dist/index.js`. In an Ant checkout, [build the package](../docs/build.md) first. The published package includes the built files.

From this directory, run all five examples with Node.js 18 or later.

```sh
node run-all.mjs
```

To run one example, pass its filename to Node.

| Command | What to look for |
| --- | --- |
| [`node basic.mjs`](basic.mjs) | The guest returns `[0, 1, 4, 9, 16]` as a JavaScript array. |
| [`node host-functions.mjs`](host-functions.mjs) | The guest calls `greet` and `multiply` and reads the host’s application name. |
| [`node isolated-runtimes.mjs`](isolated-runtimes.mjs) | Two instances keep separate counters. One ends at `11`, the other at `105`. |
| [`node rules-engine.mjs`](rules-engine.mjs) | Two rules read the same order in fresh instances. The subtotal is `130` and the discount is `0.15`. |
| [`node limits-and-errors.mjs`](limits-and-errors.mjs) | A guest exception, a cyclic result and an infinite loop produce three different errors. |

[Run in a browser](../docs/browser.md) · [Pass data and functions](../docs/values.md) · [All docs](../docs/index.md)
