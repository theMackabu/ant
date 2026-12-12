const assert = require('node:assert');
const path = require('node:path');

const native = process.platform === 'win32' ? 'win32' : 'posix';
const foreign = native === 'win32' ? 'posix' : 'win32';

assert.strictEqual(path[native], path);
assert.deepStrictEqual(Object.keys(path).slice(-3), ['win32', 'posix', '_makeLong']);

const other = path[foreign];
assert.notStrictEqual(other, path);
assert.strictEqual(path[foreign], other);
assert.strictEqual(other[foreign], other);
assert.strictEqual(other[native], path);
assert.strictEqual(require(`node:path/${foreign}`), other);
assert.strictEqual(require(`node:path/${native}`), path);
assert.deepStrictEqual(Object.keys(other), Object.keys(path));
assert.strictEqual(other._makeLong, other.toNamespacedPath);

const descriptor = Object.getOwnPropertyDescriptor(path, foreign);
assert.strictEqual(descriptor.value, other);
assert.strictEqual(descriptor.writable, true);
assert.strictEqual(descriptor.enumerable, true);

assert.strictEqual(path.win32.join('C:\\a', '..', 'b'), 'C:\\b');
assert.strictEqual(path.posix.join('/a', '..', 'b'), '/b');
assert.strictEqual(path.win32.basename('C:\\dir\\file.txt', '.txt'), 'file');
assert.strictEqual(path.posix.relative('/a/b', '/a/c'), '../c');

console.log('path platform objects ok');
