import assert from 'node:assert';

const source = `
  export const [p = 1, { q = 2, ...r } = { z: 3 }, ...s] = [];
  export let [[n = 5]] = [[]];
  export var { v = 6, w: { x = 7 } = {} } = {};
`;
const ns = await import('data:text/javascript,' + encodeURIComponent(source));

assert.deepStrictEqual(Object.keys(ns).sort(), ['n', 'p', 'q', 'r', 's', 'v', 'x']);
assert.deepStrictEqual([ns.p, ns.q, ns.r, ns.s, ns.n, ns.v, ns.x], [1, 2, { z: 3 }, [], 5, 6, 7]);

console.log('ok');
