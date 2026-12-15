// @ant: prefix_only
import { dlopen as openLibrary, suffix } from 'ant:ffi';
import binding from 'ant:internal/ffi';
import { Buffer } from 'node:buffer';

const types = Object.freeze({
  VOID: 'void', POINTER: 'pointer', BUFFER: 'buffer', ARRAY_BUFFER: 'arraybuffer',
  FUNCTION: 'function', BOOL: 'bool', CHAR: 'char', STRING: 'string',
  FLOAT: 'float', DOUBLE: 'double',
  INT_8: 'int8', UINT_8: 'uint8', INT_16: 'int16', UINT_16: 'uint16',
  INT_32: 'int32', UINT_32: 'uint32', INT_64: 'int64', UINT_64: 'uint64',
  FLOAT_32: 'float32', FLOAT_64: 'float64'
});

const nativeTypes = new Map(Object.entries({
  void: 'void', char: binding.charType, bool: 'uint8',
  int8: 'int8', i8: 'int8', uint8: 'uint8', u8: 'uint8',
  int16: 'int16', i16: 'int16', uint16: 'uint16', u16: 'uint16',
  int32: 'int', i32: 'int', uint32: 'uint32', u32: 'uint32',
  int64: 'int64', i64: 'int64', uint64: 'uint64', u64: 'uint64',
  float32: 'float', f32: 'float', float: 'float',
  float64: 'double', f64: 'double', double: 'double',
  ptr: 'pointer', pointer: 'pointer', string: 'pointer', str: 'pointer',
  buffer: 'pointer', arraybuffer: 'pointer', function: 'pointer'
}));

function invalid(message, code = 'ERR_INVALID_ARG_VALUE') {
  throw Object.assign(new TypeError(message), { code });
}

function expect(condition, message) {
  if (!condition) invalid(message, 'ERR_INVALID_ARG_TYPE');
}

function nativeType(name, argument) {
  expect(typeof name === 'string', 'FFI type must be a string');
  const type = nativeTypes.get(name);
  if (!type || (argument && type === 'void')) invalid(`Unsupported FFI type: ${name}`);
  return type;
}

function signature(definition) {
  expect(definition !== null && typeof definition === 'object', 'Function signature must be an object');
  const { return: result = 'void', arguments: params = [] } = definition;
  expect(Array.isArray(params), 'FFI arguments must be an array');
  return { returns: nativeType(result, false), args: Array.from(params, p => nativeType(p, true)) };
}

// Native code can retain callback addresses even after JS drops the library.
const callbackOwners = new Set();

function callbackTarget(entry, zero) {
  return (...args) => {
    const fn = entry.strong ?? entry.weak.deref();
    if (!fn) return zero;
    entry.active++;
    try {
      return fn(...args);
    } finally {
      entry.active--;
    }
  };
}

class DynamicLibrary {
  #handle;
  #symbols = new Map();
  #functions = new Map();
  #signatures = new Map();
  #callbacks = new Map();

  constructor(path) {
    expect(path === null || typeof path === 'string', 'Expected a library path or null');
    if (path?.includes('\0')) invalid('Library path contains a null byte');
    try {
      this.#handle = openLibrary(path);
    } catch (error) {
      error.code = 'ERR_FFI_CALL_FAILED';
      throw error;
    }
    Object.defineProperty(this, 'path', { value: path ?? '', enumerable: true });
  }

  #checkOpen() {
    if (!this.#handle) throw Object.assign(new Error('Library is closed'), { code: 'ERR_FFI_LIBRARY_CLOSED' });
  }

  get functions() { return this.getFunctions(); }
  get symbols() { return this.getSymbols(); }

  getSymbol(name) {
    this.#checkOpen();
    expect(typeof name === 'string', 'Symbol name must be a string');
    if (!name || name.includes('\0')) invalid('Invalid symbol name');
    if (!this.#symbols.has(name)) this.#symbols.set(name, binding.getSymbol(this.#handle, name));
    return this.#symbols.get(name);
  }

  getSymbols() {
    this.#checkOpen();
    const symbols = Object.create(null);
    for (const [name, address] of this.#symbols) symbols[name] = address;
    return symbols;
  }

  #bind(pointer, sig, name) {
    const fn = binding.bindFunction(this.#handle, pointer, sig);
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: sig.args.length, configurable: true });
    fn.pointer = pointer;
    return fn;
  }

  toFunction(pointer, definition) {
    this.#checkOpen();
    expect(typeof pointer === 'bigint', 'Expected a function pointer');
    return this.#bind(pointer, signature(definition), '');
  }

  getFunction(name, definition) {
    this.#checkOpen();
    const sig = signature(definition);
    const key = sig.returns + '(' + sig.args.join(',') + ')';
    if (this.#functions.has(name)) {
      if (this.#signatures.get(name) !== key) invalid(`Function ${name} was already requested with a different signature`);
      return this.#functions.get(name);
    }
    const fn = this.#bind(this.getSymbol(name), sig, name);
    this.#functions.set(name, fn);
    this.#signatures.set(name, key);
    return fn;
  }

  getFunctions(definitions) {
    this.#checkOpen();
    const functions = Object.create(null);
    if (definitions === undefined) {
      for (const [name, fn] of this.#functions) functions[name] = fn;
    } else {
      expect(definitions !== null && typeof definitions === 'object', 'Expected symbol definitions');
      for (const [name, def] of Object.entries(definitions)) functions[name] = this.getFunction(name, def);
    }
    return functions;
  }

  registerCallback(definition, callback) {
    this.#checkOpen();
    if (arguments.length === 1) {
      callback = definition;
      definition = {};
    }
    expect(typeof callback === 'function', 'Expected a callback function');
    const sig = signature(definition);
    const entry = { strong: callback, weak: new WeakRef(callback), active: 0 };
    entry.handle = binding.callback(sig, callbackTarget(entry, sig.returns === 'pointer' ? 0n : 0));
    this.#checkOpen();
    this.#callbacks.set(entry.handle.pointer, entry);
    callbackOwners.add(this);
    return entry.handle.pointer;
  }

  #callback(pointer) {
    this.#checkOpen();
    expect(typeof pointer === 'bigint', 'Expected a callback pointer');
    const entry = this.#callbacks.get(pointer);
    if (!entry) invalid('Callback not found');
    return entry;
  }

  refCallback(pointer) {
    const entry = this.#callback(pointer);
    const fn = entry.weak.deref();
    if (!fn) invalid('Callback has been garbage collected');
    entry.strong = fn;
  }

  unrefCallback(pointer) {
    const entry = this.#callback(pointer);
    if (!entry.weak.deref()) invalid('Callback has been garbage collected');
    entry.strong = undefined;
  }

  unregisterCallback(pointer) {
    const entry = this.#callback(pointer);
    if (entry.active) invalid('Cannot unregister a running callback');
    entry.handle.close();
    this.#callbacks.delete(pointer);
    if (!this.#callbacks.size) callbackOwners.delete(this);
  }

  close() {
    if (!this.#handle) return;
    for (const entry of this.#callbacks.values()) {
      if (entry.active) invalid('Cannot close a library from its callback');
    }
    for (const entry of this.#callbacks.values()) entry.handle.close();
    this.#callbacks.clear();
    callbackOwners.delete(this);
    this.#handle.close();
    this.#handle = null;
    this.#functions.clear();
    this.#symbols.clear();
    this.#signatures.clear();
  }

  [Symbol.dispose]() { this.close(); }
}

function dlopen(path, definitions) {
  const lib = new DynamicLibrary(path);
  try {
    return { lib, functions: lib.getFunctions(definitions), [Symbol.dispose]() { lib.close(); } };
  } catch (error) {
    lib.close();
    throw error;
  }
}

function dlclose(lib) {
  expect(lib instanceof DynamicLibrary, 'Expected a DynamicLibrary');
  lib.close();
}

function dlsym(lib, name) {
  expect(lib instanceof DynamicLibrary, 'Expected a DynamicLibrary');
  return lib.getSymbol(name);
}

const { getRawPointer, getCurrentEventLoop, toString, toArrayBuffer, memory } = binding;

function toBuffer(pointer, length, copy = true) {
  return Buffer.from(toArrayBuffer(pointer, length, copy));
}

function writeBytes(bytes, pointer, length, terminator = 0) {
  expect(typeof length === 'number', 'Expected a numeric length');
  if (!Number.isSafeInteger(length) || length < bytes.byteLength + terminator)
    throw Object.assign(new RangeError('Invalid destination length'), { code: 'ERR_OUT_OF_RANGE' });
  const dest = new Uint8Array(toArrayBuffer(pointer, bytes.byteLength + terminator, false));
  dest.set(bytes);
  if (terminator) dest.fill(0, bytes.byteLength);
}

function exportString(str, pointer, length, encoding = 'utf8') {
  expect(typeof str === 'string' && typeof encoding === 'string', 'Expected a string and encoding');
  if (!Buffer.isEncoding(encoding)) invalid('Unknown encoding');
  const terminator = /^(utf-?16le|ucs-?2)$/i.test(encoding) ? 2 : 1;
  writeBytes(Buffer.from(str, encoding), pointer, length, terminator);
}

function exportBuffer(buffer, pointer, length) {
  expect(Buffer.isBuffer(buffer), 'Expected a Buffer');
  writeBytes(buffer, pointer, length);
}

function exportArrayBuffer(buffer, pointer, length) {
  expect(buffer instanceof ArrayBuffer, 'Expected an ArrayBuffer');
  writeBytes(new Uint8Array(buffer), pointer, length);
}

function exportArrayBufferView(view, pointer, length) {
  expect(ArrayBuffer.isView(view), 'Expected an ArrayBufferView');
  writeBytes(new Uint8Array(view.buffer, view.byteOffset, view.byteLength), pointer, length);
}

function accessors(type) {
  return [
    (pointer, offset = 0) => memory(type, pointer, offset),
    (pointer, offset, value) => memory(type, pointer, offset, value)
  ];
}

const [getInt8, setInt8] = accessors('int8');
const [getUint8, setUint8] = accessors('uint8');
const [getInt16, setInt16] = accessors('int16');
const [getUint16, setUint16] = accessors('uint16');
const [getInt32, setInt32] = accessors('int');
const [getUint32, setUint32] = accessors('uint32');
const [getInt64, setInt64] = accessors('int64');
const [getUint64, setUint64] = accessors('uint64');
const [getFloat32, setFloat32] = accessors('float');
const [getFloat64, setFloat64] = accessors('double');

export {
  DynamicLibrary, dlopen, dlclose, dlsym, suffix, types, getCurrentEventLoop, getRawPointer,
  toString, toArrayBuffer, toBuffer, exportString, exportBuffer, exportArrayBuffer, exportArrayBufferView,
  getInt8, getUint8, getInt16, getUint16, getInt32, getUint32, getInt64, getUint64, getFloat32, getFloat64,
  setInt8, setUint8, setInt16, setUint16, setInt32, setUint32, setInt64, setUint64, setFloat32, setFloat64
};

export default {
  DynamicLibrary, dlopen, dlclose, dlsym, suffix, types, getCurrentEventLoop, getRawPointer,
  toString, toArrayBuffer, toBuffer, exportString, exportBuffer, exportArrayBuffer, exportArrayBufferView,
  getInt8, getUint8, getInt16, getUint16, getInt32, getUint32, getInt64, getUint64, getFloat32, getFloat64,
  setInt8, setUint8, setInt16, setUint16, setInt32, setUint32, setInt64, setUint64, setFloat32, setFloat64
};
