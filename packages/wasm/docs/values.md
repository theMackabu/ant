# Pass data and functions

The host is the browser or Node.js program that creates an instance. The guest is the JavaScript you pass to `ant.eval()`.

Pass an order and a pricing function in `globals`. The guest can read the order and call the function by name.

```js
import { Ant } from '@antjs.org/wasm';

const order = { price: 35, quantity: 2 };
const ant = await Ant.create({
  globals: {
    order,
    subtotal: item => item.price * item.quantity
  }
});

try {
  console.log(await ant.eval('++order.quantity; subtotal(order)'));
  console.log(order.quantity);
} finally {
  ant.dispose();
}
```

The guest changes its copy of the order and passes it to `subtotal`. The host prints `105` for the new subtotal and `2` for the original quantity.

## Values

Numbers, booleans, strings, BigInts, `null` and `undefined` cross in either direction. Numbers retain `NaN`, infinities and negative zero. Strings retain unpaired UTF-16 surrogates.

Ant copies arrays by index and objects by their own enumerable string keys. Two references to the same object produce two independent copies. Reading a property can run its getter. Cycles, symbol values, nested functions and guest promises cannot cross.

Each transfer allows 256 levels of nesting and 1,048,576 entries per container. UTF-16 text, scalar data and container metadata count toward a 64 MiB transfer budget. The instance’s [memory limit](api.md#antcreateoptions) applies separately.

## Host functions

Supply a function directly in `globals`. Its arguments and return value follow the same copy rules. Return synchronously. If the function throws or returns a promise, guest code can catch a `TypeError` at the call site.

[Host functions](../examples/host-functions.mjs) · [Order rules](../examples/rules-engine.mjs) · [All docs](index.md)
