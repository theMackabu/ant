import { createMemory, createRuntime } from './module.js';

const MAX_TIMEOUT = 0xffffffff;
const SHORT_STRING_LIMIT = 32;
const errorConstructors = { TypeError, SyntaxError, ReferenceError, RangeError };

export class AntTimeoutError extends Error {
  constructor(message = 'Execution timed out') {
    super(message);
    this.name = 'AntTimeoutError';
  }
}

export class AntDisposedError extends Error {
  constructor(message = 'This Ant instance has been disposed') {
    super(message);
    this.name = 'AntDisposedError';
  }
}

export class Ant {
  #runtime;
  #evaluating = false;

  constructor(token, runtime) {
    if (token !== Ant) {
      throw new TypeError('Use Ant.create() to create an instance');
    }

    this.#runtime = runtime;
  }

  static async create(options = {}) {
    const { timeout, globals, memoryLimit } = parseOptions(options);
    const memory = createMemory(memoryLimit);
    const callbacks = [];
    const host = createHostImports(memory, callbacks);
    const runtime = await createRuntime(memory, host, timeout);

    try {
      installGlobals(runtime, globals, callbacks);
      return new Ant(Ant, runtime);
    } catch (error) {
      runtime.free();
      throw error;
    }
  }

  async eval(source) {
    if (!this.#runtime) throw new AntDisposedError();
    if (typeof source !== 'string') throw new TypeError('source must be a string');
    if (source.includes('\0')) throw new TypeError('source cannot contain NUL characters');
    if (this.#evaluating) throw new Error('Ant.eval cannot be called recursively');

    this.#evaluating = true;
    try {
      return this.#runtime.eval(source);
    } finally {
      this.#evaluating = false;
    }
  }

  dispose() {
    if (this.#evaluating) {
      throw new Error('Ant cannot be disposed during evaluation');
    }

    this.#runtime?.free();
    this.#runtime = null;
  }

  [Symbol.dispose ?? Symbol.for('Symbol.dispose')]() {
    this.dispose();
  }
}

function parseOptions(options) {
  if (options === null || typeof options !== 'object') {
    throw new TypeError('Ant.create options must be an object');
  }

  const { timeout = 0 } = options;
  const globals = options.globals ?? {};
  const { memoryLimit } = options;

  if (!Number.isSafeInteger(timeout) || timeout < 0 || timeout > MAX_TIMEOUT) {
    throw new RangeError(`timeout must be an integer from 0 through ${MAX_TIMEOUT} milliseconds`);
  }

  if (typeof globals !== 'object' || Array.isArray(globals)) {
    throw new TypeError('globals must be an object');
  }

  return { timeout, globals, memoryLimit };
}

function installGlobals(runtime, globals, callbacks) {
  for (const [name, value] of Object.entries(globals)) {
    if (name.includes('\0')) {
      throw new TypeError('global names cannot contain NUL characters');
    }

    let callbackId = -1;
    if (typeof value === 'function') {
      callbackId = callbacks.length;
      callbacks.push(value);
    }

    runtime.set_global(name, value, callbackId);
  }
}

function guestError(name = 'Error', message = 'Ant evaluation failed', stack) {
  const ErrorClass = Object.hasOwn(errorConstructors, name) ? errorConstructors[name] : Error;
  const error = new ErrorClass(message);

  error.name = name;
  if (stack !== undefined) error.stack = stack;
  return error;
}

function hostMessage(error) {
  const message = error?.message;
  if (typeof message === 'string' && message.length > 0) return message;
  return String(error) || 'Host function failed';
}

function createHostImports(memory, callbacks) {
  let view = new DataView(memory.buffer);

  function memoryView() {
    if (view.buffer !== memory.buffer) {
      view = new DataView(memory.buffer);
    }
    return view;
  }

  function readText(pointer, units) {
    return readUtf16(memoryView(), pointer, units);
  }

  return {
    length: value => value.length,
    at: (value, index) => value[index],

    push(array, value) {
      try {
        array.push(value);
        return true;
      } catch {
        return false;
      }
    },

    put(object, pointer, units, value) {
      const key = readText(pointer, units);
      if (!(key in object)) {
        object[key] = value;
        return;
      }

      Object.defineProperty(object, key, {
        value,
        enumerable: true,
        writable: true,
        configurable: true
      });
    },

    read_text: readText,

    write_text(pointer, units, value) {
      if (typeof value !== 'string' || value.length !== units) return false;

      const target = memoryView();
      for (let i = 0; i < units; i++) {
        target.setUint16(pointer + i * 2, value.charCodeAt(i), true);
      }
      return true;
    },

    invoke(id, args) {
      const callback = callbacks[id];
      const result = callback(...args);

      if (typeof result?.then === 'function') {
        throw new TypeError('Host functions must return synchronously');
      }
      return result;
    },

    guest_error: guestError,
    host_message: hostMessage,
    timeout_error: () => new AntTimeoutError(),
    memory_error: () => new WebAssembly.RuntimeError('Ant WebAssembly memory limit exceeded')
  };
}

let utf16Decoder;

function readUtf16(view, offset, units) {
  if (units <= SHORT_STRING_LIMIT) return readCodeUnits(view, offset, units);

  try {
    utf16Decoder ??= new TextDecoder('utf-16le', { fatal: true, ignoreBOM: true });
    const bytes = new Uint8Array(view.buffer, offset, units * 2);
    return utf16Decoder.decode(bytes);
  } catch {
    return readCodeUnits(view, offset, units);
  }
}

function readCodeUnits(view, offset, units) {
  let text = '';
  for (let i = 0; i < units; i++) {
    const codeUnit = view.getUint16(offset + i * 2, true);
    text += String.fromCharCode(codeUnit);
  }
  return text;
}
