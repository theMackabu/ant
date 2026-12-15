const assert = require('node:assert/strict');
const ffi = require('node:ffi');
const bytes = new Uint8Array(32);
const ptr = ffi.getRawPointer(bytes.buffer);

for (const [type, value] of [
  ['Int8', -128], ['Uint8', 255], ['Int16', -32768], ['Uint16', 65535],
  ['Int32', -2147483648], ['Uint32', 4294967295],
  ['Int64', -(1n << 63n)], ['Uint64', (1n << 64n) - 1n],
  ['Float32', 1.25], ['Float64', Math.PI]
]) {
  ffi['set' + type](ptr, 1, value);
  assert.equal(ffi['get' + type](ptr, 1), value, type);
  assert.equal(ffi['get' + type](ptr + 1n), value, type);
}
ffi.setUint64(ptr, 0, 42);
assert.equal(ffi.getUint64(ptr), 42n);
assert.throws(() => ffi.setUint64(ptr, 0, -1n));
assert.throws(() => ffi.setInt64(ptr, 0, 1n << 63n));
assert.throws(() => ffi.setUint8(ptr, 0, 256));
assert.throws(() => ffi.setInt8(ptr, 0));
assert.throws(() => ffi.getInt32(ptr, -1));
assert.throws(() => ffi.getUint8(0n));
assert.throws(() => ffi.getRawPointer({}), { code: 'ERR_INVALID_ARG_TYPE' });
assert.equal(ffi.getRawPointer(new ArrayBuffer(0)), 0n);
assert.equal(ffi.getRawPointer(bytes.subarray(3, 3)), ptr + 3n);
assert.equal(ffi.getRawPointer(new DataView(bytes.buffer, 5, 0)), ptr + 5n);
const detached = new ArrayBuffer(8);
const detachedView = new Uint8Array(detached);
detached.transfer();
for (const source of [detached, detachedView]) {
  assert.throws(() => ffi.getRawPointer(source), { code: 'ERR_INVALID_ARG_VALUE' });
}
assert.throws(() => ffi.toArrayBuffer(0n, 1));
assert.throws(() => ffi.toArrayBuffer(ptr, -1));
assert.equal(ffi.toArrayBuffer(0n, 0).byteLength, 0);

bytes.fill(255);
ffi.exportString('abc', ptr, 4);
assert.equal(ffi.toString(ptr), 'abc');
assert.equal(bytes[3], 0);
assert.equal(bytes[4], 255);
assert.throws(() => ffi.exportString('abc', ptr, 3));
ffi.exportString('ab', ptr, 6, 'utf16le');
assert.deepEqual([...bytes.subarray(0, 6)], [97, 0, 98, 0, 0, 0]);
ffi.exportBuffer(Buffer.from([7, 8]), ptr, 2);
assert.equal(bytes[0], 7);
const source = new Uint8Array([9, 10, 11, 12]);
ffi.exportArrayBuffer(source.buffer, ptr, 4);
assert.equal(bytes[0], 9);
ffi.exportArrayBufferView(new DataView(source.buffer, 1, 2), ptr, 2);
assert.equal(bytes[0], 10);
assert.equal(bytes[1], 11);
assert.throws(() => ffi.exportArrayBufferView(source, ptr, 3));
assert.throws(() => ffi.exportBuffer(source, ptr, 4));
const copy = new Uint8Array(ffi.toArrayBuffer(ptr, 4));
const bufferCopy = ffi.toBuffer(ptr, 4);
const shared = new Uint8Array(ffi.toArrayBuffer(ptr, 4, false));
const bufferView = ffi.toBuffer(ptr, 4, false);
assert.ok(Buffer.isBuffer(bufferView));
shared[0] = 17;
assert.equal(bufferView[0], 17);
assert.equal(bytes[0], 17);
bufferView[0] = 18;
assert.equal(bytes[0], 18);
assert.equal(copy[0], 10);
assert.equal(bufferCopy[0], 10);
console.log('node:ffi memory ok');
