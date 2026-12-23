import {
  DEFAULT_MEMORY_LIMIT,
  INITIAL_MEMORY,
  MAX_MEMORY_LIMIT,
  WASM_PAGE_SIZE
} from './abi.js';
import { createBindings } from './bindings.js';

const MAX_RANDOM_BYTES = 65_536;
const WASI_ERRNO_FAULT = 21;

export function createMemory(memoryLimit) {
  const limit = memoryLimit ?? DEFAULT_MEMORY_LIMIT;
  if (
    !Number.isSafeInteger(limit) ||
    limit < INITIAL_MEMORY ||
    limit > MAX_MEMORY_LIMIT ||
    limit % WASM_PAGE_SIZE !== 0
  ) {
    throw new RangeError(
      `memoryLimit must be an integer aligned to ${WASM_PAGE_SIZE} bytes ` +
      `between ${INITIAL_MEMORY} and ${MAX_MEMORY_LIMIT} bytes`
    );
  }

  return new WebAssembly.Memory({
    initial: INITIAL_MEMORY / WASM_PAGE_SIZE,
    maximum: limit / WASM_PAGE_SIZE
  });
}

export async function createRuntime(memory, host, timeout) {
  const module = await getCompiledModule();
  const crypto = await getCrypto();
  const bindings = createBindings(memory, host);

  const { exports } = new WebAssembly.Instance(module, {
    ant: {
      now_ms: () => globalThis.performance?.now?.() ?? Date.now(),
      wall_ms: wallTime,
      output() {}
    },
    './ant_bg.js': bindings,
    wasi_snapshot_preview1: createWasiImports(memory, crypto)
  });

  bindings.__wbg_set_wasm(exports);
  exports.__wbindgen_start();
  exports._initialize();

  const runtime = bindings.Runtime.create(timeout);
  if (!runtime) throw new WebAssembly.RuntimeError('Unable to initialize Ant');
  return runtime;
}

let compiledModulePromise;

function getCompiledModule() {
  compiledModulePromise ??= compileModule().catch(error => {
    compiledModulePromise = undefined;
    throw error;
  });

  return compiledModulePromise;
}

async function compileModule() {
  const url = new URL('./ant.wasm', import.meta.url);

  if (url.protocol === 'file:') {
    const { readFile } = await import('node:fs/promises');
    return WebAssembly.compile(await readFile(url));
  }

  const response = await fetch(url);
  if (!response.ok) {
    throw new Error(`Unable to load ${url}: HTTP ${response.status}`);
  }

  const compileBuffered = async () => WebAssembly.compile(await response.arrayBuffer());
  if (typeof WebAssembly.compileStreaming !== 'function') return compileBuffered();

  try {
    return await WebAssembly.compileStreaming(response.clone());
  } catch {
    return compileBuffered();
  }
}

function wallTime() {
  const { performance } = globalThis;
  if (performance?.timeOrigin != null && typeof performance.now === 'function') {
    return performance.timeOrigin + performance.now();
  }
  return Date.now();
}

async function getCrypto() {
  if (globalThis.crypto?.getRandomValues) return globalThis.crypto;

  if (typeof process !== 'undefined' && process.versions?.node) {
    const { webcrypto } = await import('node:crypto');
    return webcrypto;
  }

  throw new WebAssembly.RuntimeError('Web Crypto is required by @antjs.org/wasm');
}

function createWasiImports(memory, crypto) {
  return {
    proc_exit(status) {
      throw new WebAssembly.RuntimeError(`Ant WASI process exited with status ${status}`);
    },

    random_get(pointer, length) {
      try {
        const bytes = new Uint8Array(memory.buffer, pointer >>> 0, length >>> 0);
        for (let offset = 0; offset < bytes.length; offset += MAX_RANDOM_BYTES) {
          crypto.getRandomValues(bytes.subarray(offset, offset + MAX_RANDOM_BYTES));
        }
        return 0;
      } catch {
        return WASI_ERRNO_FAULT;
      }
    }
  };
}
