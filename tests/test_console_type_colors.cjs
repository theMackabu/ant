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

console.log('console type colors OK');
