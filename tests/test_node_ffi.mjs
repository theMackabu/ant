import assert from 'node:assert/strict';
import { createRequire, isBuiltin, builtinModules } from 'node:module';
import ffi, { DynamicLibrary, dlopen, dlsym, dlclose, types } from 'node:ffi';

const require = createRequire(import.meta.url);
assert.equal(require('node:ffi').dlopen, dlopen);
assert.equal((await import('node:ffi')).default, ffi);
assert.equal(process.getBuiltinModule('node:ffi').dlopen, dlopen);
assert.equal(isBuiltin('node:ffi'), true);
assert.equal(isBuiltin('ffi'), false);
assert.equal(process.getBuiltinModule('ffi'), undefined);
assert.deepEqual(builtinModules.filter(id => id === 'ffi' || id.endsWith(':ffi')), ['node:ffi']);
assert.equal(import.meta.resolve('node:ffi'), 'node:ffi');
assert.equal(import.meta.resolve('ant:ffi'), 'ant:ffi');
const ant = require('ant:ffi');
assert.equal(ffi.suffix, ant.suffix);
assert.notEqual(ffi.dlopen, ant.dlopen);
assert.equal(typeof ant.pointer, 'function');
assert.equal(ffi.pointer, undefined);
assert.equal(types.UINT_32, 'uint32');
assert.equal(typeof ffi.getCurrentEventLoop(), 'bigint');
assert.ok(ffi.getCurrentEventLoop() > 0n);

const path = process.platform === 'darwin' ? 'libSystem.dylib'
  : process.platform === 'win32' ? 'msvcrt.dll' : 'libc.so.6';
const absSig = { arguments: ['i32'], return: 'i32' };
const size = process.arch === 'ia32' || process.arch === 'arm' ? 'uint32' : 'uint64';
const handle = dlopen(path, {
  abs: absSig,
  strlen: { arguments: ['str'], return: size },
  strchr: { arguments: ['pointer', 'int32'], return: 'ptr' },
  qsort: { arguments: ['buffer', size, size, 'function'] }
});
const { lib, functions: { abs, strlen, strchr, qsort } } = handle;
assert.equal(lib.path, path);
assert.equal(abs(-23), 23);
assert.equal(abs.length, 1);
assert.equal(abs.pointer, dlsym(lib, 'abs'));
assert.equal(abs, lib.getFunction('abs', { arguments: ['int32'], return: 'int32' }));
assert.equal(abs, lib.functions.abs);
assert.equal(abs, lib.getFunctions().abs);
assert.equal(lib.symbols.abs, lib.getSymbols().abs);
assert.deepEqual(Object.keys(lib.getFunctions({ abs: absSig })), ['abs']);
assert.throws(() => lib.getFunction('abs', {}), { code: 'ERR_INVALID_ARG_VALUE' });
assert.throws(() => lib.getSymbol('ant_missing_symbol_12345'), { code: 'ERR_FFI_CALL_FAILED' });
assert.throws(() => lib.getFunction('abs', { arguments: ['void'] }));
assert.throws(() => lib.getFunction('abs', { return: 'unsupported' }));
assert.throws(() => abs(0.5), { code: 'ERR_INVALID_ARG_VALUE' });
assert.throws(() => abs(2 ** 31));
assert.throws(() => abs());
assert.equal(strlen('aé'), size === 'uint64' ? 3n : 3);

const bytes = new Uint8Array([42, 65, 66, 67, 0]);
const view = bytes.subarray(1);
const address = ffi.getRawPointer(view);
assert.equal(address, ffi.getRawPointer(bytes.buffer) + 1n);
assert.equal(address, ffi.getRawPointer(new DataView(bytes.buffer, 1)));
for (const value of [view, address, new DataView(bytes.buffer, 1)]) {
  assert.equal(strchr(value, 66), address + 1n);
  assert.equal(strchr(value, 88), 0n);
}
assert.equal(ffi.toString(address), 'ABC');
assert.equal(ffi.toString(0n), null);
assert.throws(() => strchr(-1n, 66));
assert.throws(() => strchr(1n << 64n, 66));

const values = new Int32Array([7, 3, 4, 1]);
const cmp = lib.registerCallback({ arguments: ['ptr', 'ptr'], return: 'i32' },
  (a, b) => ffi.getInt32(a) - ffi.getInt32(b));
assert.equal(typeof cmp, 'bigint');
lib.unrefCallback(cmp);
lib.refCallback(cmp);
qsort(values, values.length, 4, cmp);
assert.deepEqual([...values], [1, 3, 4, 7]);
lib.unregisterCallback(cmp);
assert.throws(() => lib.unregisterCallback(cmp), { code: 'ERR_INVALID_ARG_VALUE' });

const other = new DynamicLibrary(process.platform === 'win32' ? path : null);
const fromPointer = other.toFunction(abs.pointer, absSig);
assert.equal(fromPointer(-8), 8);
assert.equal(fromPointer.pointer, abs.pointer);
assert.notEqual(other.toFunction(abs.pointer, absSig), fromPointer);
assert.deepEqual(Object.keys(other.functions), []);
assert.deepEqual(Object.keys(other.symbols), []);
assert.throws(() => other.toFunction(0n, absSig));
assert.throws(() => other.toFunction(-1n, absSig));
assert.throws(() => other.toFunction(1n << 64n, absSig));

let blocked = 0;
const voidCallback = other.registerCallback(() => {
  try { other.close(); } catch { blocked++; }
  try { other.unregisterCallback(voidCallback); } catch { blocked++; }
});
other.toFunction(voidCallback, {})();
assert.equal(blocked, 2);
other.unregisterCallback(voidCallback);

for (const [type, value] of [
  ['i8', -128], ['u8', 255], ['i16', -32768], ['u16', 65535],
  ['i32', -2147483648], ['u32', 4294967295], ['f32', -1.25], ['f64', Math.PI],
  ['i64', -(1n << 63n)], ['u64', (1n << 64n) - 1n], ['bool', 1], ['char', 65],
  ['ptr', address], ['arraybuffer', 0n]
]) {
  const sig = { arguments: [type], return: type };
  const cb = other.registerCallback(sig, v => v);
  const fn = other.toFunction(cb, sig);
  assert.equal(fn(value), value, type);
  if (type === 'u64' || type === 'i64') {
    assert.equal(fn(42), 42n);
    assert.throws(() => fn(2 ** 53));
    assert.throws(() => fn(1n << 64n));
  }
  other.unregisterCallback(cb);
}
dlclose(other);
assert.throws(() => fromPointer(1), { code: 'ERR_FFI_LIBRARY_CLOSED' });
handle[Symbol.dispose]();
lib[Symbol.dispose]();
assert.throws(() => abs(-2), { code: 'ERR_FFI_LIBRARY_CLOSED' });
assert.throws(() => lib.getSymbols(), { code: 'ERR_FFI_LIBRARY_CLOSED' });
assert.throws(() => lib.getFunctions(), { code: 'ERR_FFI_LIBRARY_CLOSED' });
assert.equal(bytes[1], 65);
console.log('node:ffi libraries ok');
