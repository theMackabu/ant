const assert = require('node:assert');

function captureColored(value) {
  const previousForceColor = process.env.FORCE_COLOR;
  const write = process.stdout.write;
  let output = '';

  process.env.FORCE_COLOR = '1';
  process.stdout.write = chunk => (output += chunk, true);
  console.log(value);
  process.stdout.write = write;

  if (previousForceColor === undefined) delete process.env.FORCE_COLOR;
  else process.env.FORCE_COLOR = previousForceColor;
  return output;
}

const green = name => `\u001b[32m${name}\u001b[0m`;
const braces = '\u001b[37m{\u001b[0m\u001b[37m}\u001b[0m\n';

class Vec3 {}
class MyMap {}
class Settings {}

assert.strictEqual(captureColored(new Intl.DateTimeFormat('en')), `${green('Intl.DateTimeFormat')} ${braces}`);
assert.strictEqual(captureColored(new WebAssembly.Memory({ initial: 1 })), `${green('WebAssembly.Memory')} ${braces}`);
assert.strictEqual(captureColored(new WeakMap()), `${green('WeakMap')} ${braces}`);
assert.strictEqual(captureColored(new WeakSet()), `${green('WeakSet')} ${braces}`);
assert.strictEqual(captureColored(new Vec3()), `Vec3 ${braces}`);
assert.strictEqual(captureColored(new MyMap()), `MyMap ${braces}`);
assert.strictEqual(captureColored(new Settings()), `Settings ${braces}`);

const colored = (value) => captureColored(value).replace(/\x1b\[([\d;]*)m/g, '<$1>').trimEnd();
const custom = require('node:util').inspect.custom;
assert.strictEqual(colored(new String('a]b')), "<32>[String: 'a]b']<0>");
assert.strictEqual(colored(new (class Name extends String {})("it's")), '<32>[String (Name): "it\'s"]<0>');
assert.strictEqual(colored(new Number(3)), '<33>[Number: 3]<0>');
assert.strictEqual(colored(Object(5n)), '<33>[BigInt: 5n]<0>');
assert.strictEqual(colored(new Boolean(false)), '<35>[Boolean: false]<0>');
assert.strictEqual(colored(Object(Symbol('q'))), '<36>[Symbol: Symbol(q)]<0>');
assert.strictEqual(colored(new Set([1]).values()), '<34>[Set Iterator]<0> <37>{<0> <33>1<0> <37>}<0>');
assert.strictEqual(colored(/a[/]b/gi), '<31>/a[/]b/gi<0>');
assert.strictEqual(colored([, , 1]), '<37>[<0> <90><2 empty items><0>, <33>1<0> <37>]<0>');
assert.ok(colored({ a: { b: { c: { d: 1 } } } }).includes('<0>c<0>: <36>[Object]<0>'));
assert.ok(colored({ s: 'x'.repeat(10005) }).endsWith("x'<0>... 5 more characters <37>}<0>"));
assert.strictEqual(colored({ [custom]: () => '\x1b[31mred 5 {x}\x1b[39m plain 7' }), '<31>red 5 {x}<39> plain <33>7<0>');
assert.strictEqual(colored({ [custom]: (depth, options) => options.stylize('Box', 'special') }), '<36>Box<39>');
assert.strictEqual(colored({ [custom]: () => 'a / b, /usr/lib/x' }), 'a / b, /usr/lib/x');

console.log('console type colors OK');
