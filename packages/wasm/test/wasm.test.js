import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import test from 'node:test';

import { Ant, AntDisposedError, AntTimeoutError } from '../dist/index.js';

test('ships the reviewed reactor import and export contract', async () => {
  const module = await WebAssembly.compile(await readFile(new URL('../dist/ant.wasm', import.meta.url)));
  const contract = JSON.parse(await readFile(new URL('../contract.json', import.meta.url), 'utf8'));
  const imports = WebAssembly.Module.imports(module).map(item => `${item.module}.${item.name}:${item.kind}`);
  const exports = WebAssembly.Module.exports(module).map(item => `${item.name}:${item.kind}`);
  assert.deepEqual(imports.sort(), contract.imports);
  assert.deepEqual(exports.sort(), contract.exports);
});

test('initializes object hashing when WASI cannot supply the seed', async t => {
  const Instance = WebAssembly.Instance;
  let seedRequested = false;
  t.mock.method(WebAssembly, 'Instance', function (module, imports) {
    const wasi = imports.wasi_snapshot_preview1;
    const random = wasi.random_get;
    wasi.random_get = (pointer, length) => {
      if (length !== 8) return random(pointer, length);
      seedRequested = true;
      return 21; // WASI ERRNO_FAULT
    };
    return new Instance(module, imports);
  });

  const ant = await Ant.create();
  try {
    assert.ok(seedRequested);
    assert.equal(await ant.eval('const obj = { answer: 42 }; obj["ans" + "wer"]'), 42);
  } finally {
    ant.dispose();
  }
});

test('keeps output sinks and value transfers working after memory growth', async t => {
  const Instance = WebAssembly.Instance;
  const output = [];
  let memory;
  t.mock.method(WebAssembly, 'Instance', function (module, imports) {
    memory = imports['./ant_bg.js'].memory;
    imports.ant.output = (fd, pointer, length) => {
      output.push({ fd, bytes: new Uint8Array(memory.buffer, pointer, length).slice() });
    };
    return new Instance(module, imports);
  });

  const ant = await Ant.create({ globals: { echo: value => value } });
  t.mock.restoreAll();
  try {
    memory.grow(1);
    assert.deepEqual(await ant.eval('echo({ after: "growth" })'), { after: 'growth' });
    assert.equal(await ant.eval(`
      const stacked = new Error('shared stack');
      stacked.code = 'E_STACK';
      Promise.reject(stacked);
      const plain = new TypeError('shared header');
      plain.stack = undefined;
      plain.code = 'E_HEADER';
      Promise.reject(plain);
      42;
    `), 42);
    assert.ok(output.length > 0);
    assert.ok(output.every(chunk => chunk.fd === 2));
    const text = Buffer.concat(output.map(chunk => chunk.bytes)).toString('utf8');
    assert.match(text, /Error: shared stack/);
    assert.match(text, /TypeError: shared header/);
    assert.match(text, /E_STACK/);
    assert.match(text, /E_HEADER/);
    assert.doesNotMatch(text, /\x1b\[/);
  } finally {
    ant.dispose();
  }
});

test('evaluates Silver and preserves instance state', async () => {
  const ant = await Ant.create();
  try {
    assert.deepEqual(await ant.eval('Array.from({ length: 5 }, (_, i) => i ** 2)'), [0, 1, 4, 9, 16]);
    await ant.eval('globalThis.answer = 42');
    assert.equal(await ant.eval('answer'), 42);
  } finally {
    ant.dispose();
  }
});

test('initializes symbols and iterator protocols with native semantics', async () => {
  const ant = await Ant.create();
  try {
    const source = await readFile(new URL('../../../tests/test_symbol_iterator_init.cjs', import.meta.url), 'utf8');
    await ant.eval(`{ const console = { log() {} }; ${source} }`);
    assert.equal(await ant.eval('Object.prototype.toString.call(Ant)'), '[object Ant]');
  } finally {
    ant.dispose();
  }
});

test('isolates globals and memory between instances', async () => {
  const [left, right] = await Promise.all([Ant.create({ memoryLimit: 32 * 1024 * 1024 }), Ant.create({ memoryLimit: 64 * 1024 * 1024 })]);
  try {
    await left.eval("globalThis.side = 'left'");
    await right.eval("globalThis.side = 'right'");
    assert.equal(await left.eval('side'), 'left');
    assert.equal(await right.eval('side'), 'right');
  } finally {
    left.dispose();
    right.dispose();
  }
});

test('shared bootstrap keeps native host APIs out of the Wasm guest', async () => {
  const ant = await Ant.create();
  try {
    assert.deepEqual(await ant.eval(`[
      'process', 'require', 'setTimeout', 'fetch', 'WebSocket', 'Worker',
      'MessageChannel', 'localStorage', 'sessionStorage', 'WebAssembly'
    ].filter(key => key in globalThis)`), []);
    assert.deepEqual(await ant.eval(`['serve', 'sleep', 'raw'].filter(key => key in Ant)`), []);
  } finally {
    ant.dispose();
  }
});

test('keeps generated bindings local when a host callback enters another instance', async () => {
  let nested;
  const other = await Ant.create({ globals: { label: () => 'other' } });
  const first = await Ant.create({
    globals: {
      label: () => 'first',
      enter() {
        nested = other.eval('label()');
        return 42;
      }
    }
  });
  try {
    assert.deepEqual(await first.eval('[label(), enter(), label()]'), ['first', 42, 'first']);
    assert.equal(await nested, 'other');
    other.dispose();
    assert.equal(await first.eval('label()'), 'first');
  } finally {
    first.dispose();
    other.dispose();
  }
});

test('preserves UTF-16 across short and long binding inputs', async () => {
  const key = 'k'.repeat(150) + '\ud800';
  const ant = await Ant.create({ globals: { [key]: 42 } });
  try {
    for (const length of [128, 129, 4096, 8]) {
      const value = 'x'.repeat(length - 3) + '\udfff';
      assert.equal(await ant.eval(`"${value}"`), value);
    }
    assert.equal(await ant.eval(`globalThis["${key}"]`), 42);
  } finally {
    ant.dispose();
  }
});

test('transfers supported values without JSON number loss', async () => {
  const ant = await Ant.create();
  try {
    const value = await ant.eval('({ u: undefined, b: 123n, n: NaN, i: Infinity, z: -0 })');
    assert.equal(value.u, undefined);
    assert.equal(value.b, 123n);
    assert.ok(Number.isNaN(value.n));
    assert.equal(value.i, Infinity);
    assert.ok(Object.is(value.z, -0));
  } finally {
    ant.dispose();
  }
});

test('preserves lone surrogates and exact data properties', async () => {
  const loneSurrogates = '\ud800value\udfff';
  const input = Object.create(null);
  Object.defineProperty(input, '__proto__', {
    enumerable: true,
    value: { changed: true }
  });
  const globals = Object.create(null);
  globals.input = input;
  globals.loneSurrogates = loneSurrogates;
  Object.defineProperty(globals, '__proto__', {
    enumerable: true,
    value: { changed: true }
  });

  const ant = await Ant.create({ globals });
  try {
    assert.equal(await ant.eval('loneSurrogates'), loneSurrogates);
    assert.deepEqual(
      await ant.eval(`({
      inputOwn: Object.prototype.hasOwnProperty.call(input, "__proto__"),
      inputPrototypeClean: Object.getPrototypeOf(input) === Object.prototype,
      globalOwn: Object.prototype.hasOwnProperty.call(globalThis, "__proto__"),
      globalPrototypeClean: Object.getPrototypeOf(globalThis) !== globalThis.__proto__,
    })`),
      {
        inputOwn: true,
        inputPrototypeClean: true,
        globalOwn: true,
        globalPrototypeClean: true
      }
    );
  } finally {
    ant.dispose();
  }
});

test('alternates small and large values across eval and host calls', async () => {
  const ant = await Ant.create({ globals: { echo: value => value } });
  try {
    for (const length of [0, 26, 27, 28, 29, 32, 33, 124, 125, 8193, 1]) {
      const text = 'x'.repeat(length);
      assert.equal(await ant.eval(`echo("x".repeat(${length}))`), text);
    }
    const units = '\ud800' + 'x'.repeat(8192) + '\udfff';
    assert.equal(await ant.eval(`echo(${JSON.stringify(units)})`), units);
    assert.deepEqual(await ant.eval('echo([undefined, null, true, false, -0, NaN, Infinity, 12n])'),
      [undefined, null, true, false, -0, NaN, Infinity, 12n]);
  } finally {
    ant.dispose();
  }
});

test('transfers nested values without invoking inherited setters or aliasing objects', async () => {
  const ant = await Ant.create({ globals: { echo: x => x } });
  try {
    const value = await ant.eval(`
      const shared = { ["__proto__"]: 1, constructor: 2, text: "雪", n: -(2n ** 96n) };
      echo([shared, shared])
    `);
    assert.notEqual(value[0], value[1]);
    assert.equal(Object.getPrototypeOf(value[0]), Object.prototype);
    assert.deepEqual(value[0], { ['__proto__']: 1, constructor: 2, text: '雪', n: -(2n ** 96n) });
    assert.deepEqual(value[0], value[1]);
    for (const text of ['\ufeff' + 'A'.repeat(64), '🦊'.repeat(100), 'x'.repeat(32) + '\ud800']) {
      assert.equal(await ant.eval(`echo(${JSON.stringify(text)})`), text);
    }
  } finally {
    ant.dispose();
  }
});

test('bounds direct transfers and recovers from failing host properties', async () => {
  const cycle = {};
  cycle.self = cycle;
  await assert.rejects(Ant.create({ globals: { cycle } }), /cyclic/);
  const ant = await Ant.create({
    globals: {
      broken: () => ({ get value() { throw new Error('host getter'); } }),
      cyclic: () => cycle,
      asyncResult: () => Promise.resolve(1)
    }
  });
  try {
    const nested = depth => `(() => { let v = 1; for (let i = 0; i < ${depth}; i++) v = [v]; return v })()`;
    assert.deepEqual((await ant.eval(nested(256))).flat(Infinity), [1]);
    await assert.rejects(ant.eval(nested(257)), /cannot be transferred/);
    await assert.rejects(ant.eval('broken()'), /host getter/);
    await assert.rejects(ant.eval('cyclic()'), /cyclic/);
    await assert.rejects(ant.eval('asyncResult()'), /synchronously/);
    assert.equal(await ant.eval('42'), 42);
  } finally {
    ant.dispose();
  }
});

test('releases partial transfers before the next result or callback', async () => {
  const ant = await Ant.create({
    globals: {
      echo: value => value,
      invalid: () => ['x'.repeat(1024), Symbol()]
    }
  });
  try {
    await assert.rejects(ant.eval('["x".repeat(1024), Symbol()]'), /cannot be transferred/);
    await assert.rejects(ant.eval('echo(["x".repeat(1024), Symbol()])'), /cannot be transferred/);
    await assert.rejects(ant.eval('invalid()'), /Cannot transfer symbol/);
    assert.equal(await ant.eval('echo(42)'), 42);
  } finally {
    ant.dispose();
  }
});

test('keeps rooted values alive across repeated guest collections', async () => {
  const ant = await Ant.create({
    memoryLimit: 64 * 1024 * 1024,
    timeout: 5_000
  });
  try {
    assert.equal(
      await ant.eval(`
      globalThis.keep = Array.from(
        { length: 4_000 },
        (_, i) => ({ i, text: String(i) }),
      );
      for (let round = 0; round < 25; round++) {
        Array.from(
          { length: 4_000 },
          (_, i) => ({ round, i, text: String(i) }),
        );
      }
      keep[3_999].text
    `),
      '3999'
    );
  } finally {
    ant.dispose();
  }
});

test('reports oversized binding inputs without trapping or poisoning the instance', async () => {
  const memoryLimit = 32 * 1024 * 1024;
  const text = 'x'.repeat(memoryLimit / 2);
  const expected = { name: 'RuntimeError', message: 'Ant WebAssembly memory limit exceeded' };
  await assert.rejects(Ant.create({ memoryLimit, globals: { text } }), expected);
  const ant = await Ant.create({ memoryLimit });
  try {
    await assert.rejects(ant.eval(text), expected);
    assert.equal(await ant.eval('21 * 2'), 42);
  } finally {
    ant.dispose();
  }
});

test('enforces the per-instance WebAssembly memory ceiling', async () => {
  const ant = await Ant.create({ memoryLimit: 32 * 1024 * 1024 });
  try {
    await assert.rejects(
      ant.eval(`
        globalThis.keep = [];
        while (true) keep.push({ text: "x".repeat(1_024) });
      `),
      /oom|memory/i
    );
  } finally {
    ant.dispose();
  }
});

test('calls synchronous host globals and makes host failures catchable', async () => {
  const ant = await Ant.create({
    globals: {
      greet: name => `Hello, ${name}!`,
      config: { enabled: true },
      fail: () => {
        throw new Error('host failed');
      }
    }
  });
  try {
    assert.equal(await ant.eval("greet('Silver')"), 'Hello, Silver!');
    assert.equal(await ant.eval('config.enabled'), true);
    assert.equal(await ant.eval('try { fail() } catch (error) { error.message }'), 'host failed');
  } finally {
    ant.dispose();
  }
});

test('normalizes hostile host exceptions without escaping the Wasm import', async () => {
  const hostile = Object.create(null);
  for (const name of ['name', 'message', 'stack']) {
    Object.defineProperty(hostile, name, {
      get() {
        throw new Error(`cannot read ${name}`);
      }
    });
  }
  hostile[Symbol.toPrimitive] = () => {
    throw new Error('cannot stringify');
  };

  const ant = await Ant.create({
    globals: {
      fail: () => {
        throw hostile;
      }
    }
  });
  try {
    assert.equal(await ant.eval('try { fail() } catch (error) { error.message }'), 'Host function failed');
    assert.equal(await ant.eval('6 * 7'), 42);
  } finally {
    ant.dispose();
  }
});

test('drains Promise reactions and resolved await continuations', async () => {
  const ant = await Ant.create();
  try {
    await ant.eval(`
      globalThis.promiseValue = 0;
      Promise.resolve(21).then(value => { promiseValue = value * 2 });
      0;
    `);
    assert.equal(await ant.eval('promiseValue'), 42);

    await ant.eval(`
      globalThis.awaitValue = 0;
      async function update() {
        await 1;
        awaitValue = 7;
      }
      update();
      0;
    `);
    assert.equal(await ant.eval('awaitValue'), 7);
    await assert.rejects(ant.eval('Promise.resolve(1)'), /cannot be transferred/);
  } finally {
    ant.dispose();
  }
});

test('preserves eval results and thrown values across the microtask checkpoint', async () => {
  const ant = await Ant.create();
  try {
    await ant.eval(`
      globalThis.checkpoints = 0;
      globalThis.schedule = () => queueMicrotask(() => {
        for (let i = 0; i < 12; i++) Array.from({ length: 4000 }, (_, n) => ({ n }));
        checkpoints++;
      });
      0
    `);
    assert.deepEqual(await ant.eval('schedule(); ({ value: [42] })'), { value: [42] });
    await assert.rejects(ant.eval('schedule(); throw new RangeError("outer")'), {
      name: 'RangeError', message: 'outer'
    });
    assert.equal(await ant.eval('checkpoints'), 2);
  } finally {
    ant.dispose();
  }
});

test('closures read captured parameters and chained microtasks finish', async () => {
  const ant = await Ant.create({ timeout: 2_000 });
  try {
    assert.deepEqual(await ant.eval(`[
      (n => (() => n)())(7),
      (function (n) { return (function () { return n - 1; })(); })(7),
      ((a, b) => [() => a, () => b].map(f => f()))('x', { y: 1 }),
      (n => { n++; return (() => n)(); })(7)
    ]`), [7, 6, ['x', { y: 1 }], 8]);

    await ant.eval(`
      globalThis.steps = 0;
      const spin = n => { steps++; if (n) queueMicrotask(() => spin(n - 1)); };
      for (let i = 0; i < 8; i++) spin(500);
      0
    `);
    assert.equal(await ant.eval('steps'), 8 * 501);
  } finally {
    ant.dispose();
  }
});

test('provides the standard library and web platform APIs', async () => {
  const ant = await Ant.create();
  try {
    assert.deepEqual(await ant.eval(`[
      Date, ArrayBuffer, DataView, Uint8Array, BigInt64Array, Buffer, Atomics, Reflect, Intl, Temporal,
      structuredClone, DOMException, TextEncoder, TextDecoder, TextEncoderStream, TextDecoderStream,
      ReadableStream, WritableStream, TransformStream, CompressionStream, DecompressionStream,
      URL, URLSearchParams, EventTarget, Event, AbortController, Headers, Blob, FormData, Request, Response,
      performance, crypto, console, queueMicrotask, navigator,
    ].filter(value => value === undefined).length`), 0);

    assert.equal(await ant.eval(`new Date(Date.UTC(2020, 1, 3)).toISOString()`), '2020-02-03T00:00:00.000Z');
    assert.equal(await ant.eval(`Math.abs(Date.now() - ${Date.now()}) < 60000`), true);
    assert.equal(await ant.eval(`Temporal.ZonedDateTime.from('2024-03-10T01:30[America/New_York]').add({ hours: 1 }).toString()`), '2024-03-10T03:30:00-04:00[America/New_York]');
    assert.equal(await ant.eval(`new TextDecoder('shift_jis').decode(new Uint8Array([0x82, 0xa0]))`), '\u3042');
    assert.equal(await ant.eval(`new URL('https://例え.jp/a/../b').href`), 'https://xn--r8jz45g.jp/b');
    assert.equal(await ant.eval(`crypto.randomUUID().length`), 36);
    await assert.rejects(ant.eval(`Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 0)`), /cannot be called/);

    await ant.eval(`
      globalThis.asyncResults = null;
      (async () => {
        const gzip = new Blob(['hello hello']).stream()
          .pipeThrough(new CompressionStream('gzip'))
          .pipeThrough(new DecompressionStream('gzip'));
        const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', new TextEncoder().encode('abc')));
        return [await new Response(gzip).text(), digest[0], await new Blob(['b', 'lob']).text()];
      })().then(value => { asyncResults = value; });
      0;
    `);
    assert.deepEqual(await ant.eval('asyncResults'), ['hello hello', 0xba, 'blob']);
  } finally {
    ant.dispose();
  }
});

test('interrupts runaway bytecode even inside guest try/catch', async () => {
  const ant = await Ant.create({ timeout: 10 });
  try {
    await assert.rejects(
      ant.eval("try { while (true) {} } catch (error) { 'escaped' }"),
      error => error instanceof AntTimeoutError && error.message === 'Execution timed out'
    );
  } finally {
    ant.dispose();
  }
});

test('keeps timeout authority through result transfer', async () => {
  const ant = await Ant.create({ timeout: 10 });
  try {
    await assert.rejects(ant.eval('({ get value() { while (true) {} } })'), AntTimeoutError);
    await assert.rejects(ant.eval(`throw new Error("Execution timed out")`), error => error instanceof Error && !(error instanceof AntTimeoutError));
    assert.deepEqual(await ant.eval('Object.keys = () => { while (true) {} }; ({ value: 42 })'), { value: 42 });
  } finally {
    ant.dispose();
  }
});

test('reports guest errors and rejects use after disposal', async () => {
  const ant = await Ant.create();
  await assert.rejects(ant.eval("throw new SyntaxError('bad source')"), error => error instanceof SyntaxError && error.message === 'bad source');
  ant[Symbol.dispose]();
  await assert.rejects(ant.eval('1'), AntDisposedError);
  ant.dispose();
});

test('validates limits and boundary inputs', async () => {
  await assert.rejects(Ant.create({ memoryLimit: 1024 }), /memoryLimit must be an integer/);
  await assert.rejects(Ant.create({ timeout: -1 }), /timeout must be an integer/);

  const ant = await Ant.create();
  try {
    await assert.rejects(ant.eval('one\0two'), /source cannot contain NUL/);
    await assert.rejects(ant.eval('(() => { const value = {}; value.self = value; return value })()'), /cannot be transferred/);
    await assert.rejects(ant.eval('(() => { const value = []; value.length = 1048577; return value })()'), /cannot be transferred/);
    await assert.rejects(ant.eval("({ get value() { throw new Error('getter failed') } })"), /cannot be transferred/);
    assert.equal(await ant.eval(`"x".replace(/(x)/, "$0-$9-$1")`), '$0-$9-x');
    assert.equal(await ant.eval('21 * 2'), 42);
  } finally {
    ant.dispose();
  }
});
