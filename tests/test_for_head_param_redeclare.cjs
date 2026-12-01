const assert = require('node:assert');

function ofHead(x) { for (var x of [2]); return x; }
function inHead(x) { for (var x in { k: 1 }); return x; }
function ofBody(x) { for (var x of [4, 5]) { var seen = x; } return [x, seen]; }
function ofCaptured(x) { const read = () => x; for (var x of [6, 7]); return read(); }
function ofPattern(x, y) { for (var [x, y] of [[3, 4]]); return [x, y]; }
function ofObjectPattern(x) { for (var { x } of [{ x: 9 }]); return x; }
function mapped(x) { for (var x of [8]); return arguments[0]; }
function strict(x) { 'use strict'; for (var x of [8]); return [x, arguments[0]]; }
function declared(x) { function x() {} return typeof x; }
function local() { var x = 1; for (var x of [2]); return x; }

for (let round = 0; round < 400; round++) {
  assert.strictEqual(ofHead(1), 2);
  assert.strictEqual(inHead(1), 'k');
  assert.deepStrictEqual(ofBody(1), [5, 5]);
  assert.strictEqual(ofCaptured(1), 7);
  assert.deepStrictEqual(ofPattern(1, 1), [3, 4]);
  assert.strictEqual(ofObjectPattern(1), 9);
  assert.strictEqual(mapped(1), 8);
  assert.deepStrictEqual(strict(1), [8, 1]);
  assert.strictEqual(declared(1), 'function');
  assert.strictEqual(local(), 2);
}

console.log('ok');
