const assert = require('node:assert');
const { spawn } = require('node:child_process');
const { Worker, isMainThread, workerData } = require('node:worker_threads');

// Whatever a script hands to WebAssembly ends in a result or an exception. It
// must not end the process, so every case runs in one of its own.

const leb = n => {
  const out = [];
  do {
    out.push((n & 0x7f) | (n > 0x7f ? 0x80 : 0));
    n >>>= 7;
  } while (n);
  return out;
};

const section = (id, body) => Buffer.concat([Buffer.from([id, ...leb(body.length)]), body]);
const wasm = (...sections) => Buffer.concat([Buffer.from([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0]), ...sections]);
const repeat = (bytes, count) => Buffer.alloc(bytes.length * count, Buffer.from(bytes));

const I32 = 0x7f;
const END = 0x0b;

// (func $empty) (func (export "f") (param i32) (result i32) (local i32)
//   (block <`open`, `depth` times> <`middle`> <`close`, `depth` times>) (local.get 0))
function nested(open, close, depth, middle = []) {
  const code = Buffer.concat([
    Buffer.from([1, 1, I32, 0x02, 0x40]), repeat(open, depth), Buffer.from(middle), repeat(close, depth), Buffer.from([END, 0x20, 0, END]),
  ]);
  return wasm(
    section(1, Buffer.from([2, 0x60, 0, 0, 0x60, 1, I32, 1, I32])),
    section(3, Buffer.from([2, 0, 1])),
    section(7, Buffer.from([1, 1, 0x66, 0, 1])),
    section(10, Buffer.concat([Buffer.from([2, 2, 0, END, ...leb(code.length)]), code])),
  );
}

// `count` types (sub $supertype(i) (func))
function subtypes(count, supertype) {
  const types = Array.from({ length: count }, (_, i) => {
    const parent = supertype(i);
    return Buffer.from([0x50, ...(parent < 0 ? [0] : [1, ...leb(parent)]), 0x60, 0, 0]);
  });
  return wasm(section(1, Buffer.concat([Buffer.from([1, 0x4e, ...leb(count)]), ...types])));
}

// (import "e" "t" (table 2 funcref)) (elem (i32.const `own`) $f)
// (func $f (export "f") (call_indirect (i32.const `other`)))
function linked(own, other) {
  return wasm(
    section(1, Buffer.from([1, 0x60, 0, 0])),
    section(2, Buffer.from([1, 1, 0x65, 1, 0x74, 1, 0x70, 0, 2])),
    section(3, Buffer.from([1, 0])),
    section(7, Buffer.from([1, 1, 0x66, 0, 0])),
    section(9, Buffer.from([1, 0, 0x41, own, END, 1, 0])),
    section(10, Buffer.from([1, 7, 0, 0x41, other, 0x11, 0, 0, END])),
  );
}

// (import "e" "h" (func $h (param i32) (result i32)))
// (func $f (export "f") (param i32) (result i32)
//   (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 0))
//     (else (i32.add (call `callee` (i32.sub (local.get 0) (i32.const 1))) (i32.const 1)))))
function counting(callee) {
  const code = [0, 0x20, 0, 0x45, 0x04, I32, 0x41, 0, 0x05, 0x20, 0, 0x41, 1, 0x6b, 0x10, callee, 0x41, 1, 0x6a, END, END];
  return wasm(
    section(1, Buffer.from([1, 0x60, 1, I32, 1, I32])),
    section(2, Buffer.from([1, 1, 0x65, 1, 0x68, 0, 0])),
    section(3, Buffer.from([1, 0])),
    section(7, Buffer.from([1, 1, 0x66, 0, 1])),
    section(10, Buffer.from([1, code.length, ...code])),
  );
}

function load(bytes, expected) {
  const valid = WebAssembly.validate(bytes);
  if (expected === 'refused') {
    assert.strictEqual(valid, false);
    assert.throws(() => new WebAssembly.Module(bytes), WebAssembly.CompileError);
    return;
  }
  try {
    const { f } = new WebAssembly.Instance(new WebAssembly.Module(bytes)).exports;
    assert.strictEqual(f(7), 7);
  } catch (error) {
    const kinds = [WebAssembly.CompileError, WebAssembly.LinkError, WebAssembly.RuntimeError, RangeError];
    if (expected !== 'any' || !kinds.some(kind => error instanceof kind)) throw error;
  }
}

const cases = {
  'nested blocks': () => load(nested([0x02, 0x40], [END], 120000), 'runs'),
  'nested loops': () => load(nested([0x03, 0x40], [END], 120000, [0x20, 1, 0x0d, 0]), 'runs'),
  'nested loops that repeat': () => load(nested([0x03, 0x40], [0x20, 1, 0x0d, 0, END], 3000), 'runs'),
  'nested ifs': () => load(nested([0x20, 0, 0x04, 0x40], [END], 10000), 'runs'),
  'nested try_tables': () => load(nested([0x02, 0x40, 0x1f, 0x40, 1, 2, 0], [0x10, 0, END, END], 60000), 'runs'),
  'many operands': () => load(nested([0x41, 1], [0x1a], 70000), 'any'),
  'a chain of subtypes': () => load(subtypes(100000, i => i - 1), 'refused'),
  'types that extend each other': () => {
    for (const count of [1, 2, 3]) load(subtypes(count, i => (i + 1) % count), 'refused');
  },
  'vectors that claim four billion entries': () => {
    for (const id of [1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 13]) load(wasm(section(id, Buffer.from([0xff, 0xff, 0xff, 0xff, 0x0f]))), 'refused');
  },
  'modules that call each other forever': async () => {
    const e = { t: new WebAssembly.Table({ element: 'anyfunc', initial: 2 }) };
    const [{ f }] = [linked(0, 1), linked(1, 0)].map(bytes => new WebAssembly.Instance(new WebAssembly.Module(bytes), { e }).exports);
    for (let again = 0; again < 2; again++) {
      assert.throws(f, /stack/);
      await new Promise(resolve => setTimeout(resolve, 1));
    }
  },
  'recursion within the limits': () => {
    const direct = new WebAssembly.Instance(new WebAssembly.Module(counting(1)), { e: { h: n => n } }).exports.f;
    assert.strictEqual(direct(4000), 4000);
    const bottom = new Error('bottom');
    let end = () => 0;
    const h = n => (n ? f(n) : end());
    const { f } = new WebAssembly.Instance(new WebAssembly.Module(counting(0)), { e: { h } }).exports;
    assert.strictEqual(f(400), 400);
    end = () => { throw bottom; };
    for (let again = 0; again < 20; again++) assert.throws(() => f(400), error => error === bottom);
    assert.strictEqual(direct(4000), 4000);
  },
  'tables over the limit': () => {
    for (const element of ['anyfunc', 'externref']) {
      for (const initial of [10000001, 4294967295]) assert.throws(() => new WebAssembly.Table({ element, initial }), RangeError);
      const table = new WebAssembly.Table({ element, initial: 1 });
      for (const delta of [10000000, 4294967294, 4294967295]) assert.throws(() => table.grow(delta), RangeError);
      assert.strictEqual(table.length, 1);
      assert.strictEqual(table.grow(2), 1);
    }
  },
};

const run = async name => {
  await cases[name]();
  console.log('ok');
};

if (!isMainThread) {
  run(workerData);
} else if (process.argv[2]) {
  const [, , name, where] = process.argv;
  assert.ok(name in cases, name);
  if (where === 'worker') new Worker(__filename, { workerData: name });
  else run(name);
} else {
  // A crash here is the finding; it needs no report to anyone else.
  const env = { ...process.env, ANT_ENABLE_CRASH_REPORTING: '0' };
  const failed = [];
  const spawned = (name, where) =>
    new Promise(resolve => {
      const child = spawn(process.execPath, [__filename, name, where], { env });
      let output = '';
      child.stdout.on('data', data => (output += data));
      child.stderr.on('data', data => (output += data));
      const timer = setTimeout(() => child.kill('SIGKILL'), 60000);
      child.on('close', (code, signal) => {
        clearTimeout(timer);
        if (code !== 0 || output.trim() !== 'ok') failed.push(`${name} (${where}): ${signal || `status ${code}`} ${output.trim().slice(-300)}`);
        resolve();
      });
    });
  const runs = Object.keys(cases).flatMap(name => [spawned(name, 'main'), spawned(name, 'worker')]);
  Promise.all(runs).then(() => {
    assert.deepStrictEqual(failed, []);
    console.log('ok');
  });
}
