const assert = require('node:assert');
const { execFileSync } = require('node:child_process');

const ways = {
  assign: () => { Object.prototype[1] = 'inherited'; },
  define: () => { Object.defineProperty(Object.prototype, 1, { value: 'inherited', configurable: true }); },
  getter: () => { Object.defineProperty(Object.prototype, '1', { get: () => 'inherited', configurable: true }); },
  reflect: () => { Reflect.set(Object.prototype, 1, 'inherited'); },
  merge: () => { Object.assign(Object.prototype, { 1: 'inherited' }); },
  computed: () => { const key = String(3 - 2); Object.prototype[key] = 'inherited'; },
};

function second() { return arguments[1]; }
function negative() { return arguments[-1]; }
function caller(n) { let last; for (let i = 0; i < n; i++) last = second(i); return last; }
function negativeCaller(n) { let last; for (let i = 0; i < n; i++) last = negative(i); return last; }
let steps = 0;
function step(at, change) {
  let mixed = steps;
  for (let i = 0; i < 2; i++) mixed = ((mixed << 5) ^ (mixed >>> 2) ^ (mixed + i * 7) ^ (at - i)) & 1048575;
  mixed += (mixed & 1) + (mixed & 2) + (mixed & 4) + (mixed & 8) + (mixed & 16) + (mixed & 32) + (mixed & 64);
  if (++steps === at) change();
  return mixed;
}
function during(n, at, change) { let missing = 0, inherited = 0; for (let i = 0; i < n; i++) { step(at, change); const value = second(i); if (value === undefined) missing++; else if (value === 'inherited') inherited++; } return `${missing} ${inherited}`; }

const way = process.argv[2];
if (way) {
  const change = ways[way];
  assert.strictEqual(caller(100000), undefined);
  assert.strictEqual(during(100000, 90000, change), '89999 10001');
  assert.strictEqual(caller(10), 'inherited');
  assert.strictEqual(caller(100000), 'inherited');
  assert.strictEqual(second(1, 2), 2);
  delete Object.prototype[1];
  assert.strictEqual(caller(100000), undefined);
  assert.strictEqual(negativeCaller(100000), undefined);
  Object.prototype[-1] = 'before';
  assert.strictEqual(negativeCaller(100000), 'before');
} else {
  for (const name of Object.keys(ways)) execFileSync(process.execPath, [...process.execArgv, __filename, name], { stdio: 'inherit' });
  console.log('ok');
}
