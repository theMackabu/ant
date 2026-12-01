const assert = require('node:assert');

const run = body => (0, eval)('(function () {' + body + '})()');
const probe = 'try { f; return "var " + typeof f; } catch (error) { return error.name; }';

assert.strictEqual(run(probe + ' { function f() {} }'), 'var undefined');
assert.strictEqual(run(probe + ' switch (1) { case 1: function f() {} }'), 'var undefined');
assert.strictEqual(run(probe + ' { let f = 1; { function f() {} } }'), 'ReferenceError');
assert.strictEqual(run(probe + ' { let f = 1; switch (1) { case 1: function f() {} } }'), 'ReferenceError');
assert.strictEqual(run(probe + ' { let f = 1; switch (1) { default: function f() {} } }'), 'ReferenceError');
assert.strictEqual(run(probe + ' for (let f;;) { { function f() {} } break; }'), 'ReferenceError');
assert.strictEqual(run(probe + ' { let [a, { f }] = [1, {}]; { function f() {} } }'), 'ReferenceError');
assert.strictEqual(run(probe + ' try { throw {}; } catch ({ f }) { switch (1) { case 1: function f() {} } }'), 'ReferenceError');
assert.strictEqual(run(probe + ' { class f {} { function f() {} } }'), 'ReferenceError');

assert.strictEqual(run('{ let f = 1; { function f() {} } } try { f; return "leaked"; } catch (error) { return error.name; }'), 'ReferenceError');
assert.strictEqual(run('{ function f() { return 7; } } return f();'), 7);
assert.strictEqual(run('switch (1) { case 1: function f() { return 8; } } return f();'), 8);
assert.strictEqual(run('try { throw 1; } catch (f) { { function f() { return 9; } } } return typeof f;'), 'function');
assert.strictEqual(run('let f = 1; { function f() {} } return typeof f;'), 'number');

assert.strictEqual(run('var seen = (function (f = 123) { switch (1) { case 1: function f() {} } return f; })(); return seen;'), 123);
assert.strictEqual(run('var seen = (function (f = 123) { { function f() {} } return f; })(); return seen;'), 123);

assert.strictEqual(run('try { x; return "var"; } catch (error) { return error.name; } switch (0) { default: function* x() {} }'), 'ReferenceError');
assert.strictEqual(run('try { x; return "var"; } catch (error) { return error.name; } { async function x() {} }'), 'ReferenceError');

assert.strictEqual(run('{ function f() { return 1; } { function f() { return 2; } } } return f();'), 1);

let trace;
{
  let shadowed = 1;
  {
    function shadowed() { trace = new Error('trace').stack; }
    for (let i = 0; i < 2000; i++) shadowed();
  }
}
assert.match(trace, /shadowed/);

console.log('PASS Annex B block functions');
