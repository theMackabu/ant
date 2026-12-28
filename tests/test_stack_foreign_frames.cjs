const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

if (process.platform === 'win32') {
  console.log('skip: native fixture requires a Unix compiler');
  process.exit(0);
}

const wasm = `
  const leb = n => { const out = []; do { out.push(n & 127 | (n > 127 ? 128 : 0)); n >>>= 7; } while (n); return out; };
  const section = (id, body) => [id, ...leb(body.length), ...body];
  const bytes = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0,
    ...section(1, [1, 0x60, 1, 127, 0]), ...section(2, [1, 1, 109, 1, 104, 0, 0]), ...section(3, [1, 0]),
    ...section(7, [1, 1, 102, 0, 1]), ...section(10, [1, 6, 0, 0x20, 0, 0x10, 0, 0x0b])]);
  const { f } = new WebAssembly.Instance(new WebAssembly.Module(bytes), { m: { h: leaf } }).exports;
  const through = kind => f(kind);
`;

const makeProgram = (kinds, setup) => `
  let stack, expected;
  function leaf(kind) {
    if (expected === undefined) return;
    if (kind !== expected) throw new Error('expected ' + expected + ', got ' + kind);
    stack = new Error('kind ' + kind).stack;
  }
  ${setup}
  function inner(kind) { through(kind); return kind; }
  function outer(kind) { return inner(kind) + 1; }
  for (let i = 0; i < 6000; i++) outer(i % ${kinds});
  for (let kind = 0; kind < ${kinds}; kind++) {
    stack = '';
    expected = kind;
    outer(kind);
    if (!stack) throw new Error('missing callback for kind ' + kind);
    console.log(stack);
  }
`;

function programs(library, kinds) {
  const program = setup => makeProgram(kinds, setup);
  const filename = JSON.stringify(library);
  const isolate = `
    const { Isolate, Callback } = require('ant:isolate');
    const guest = new Isolate({ thread: 'current', globals: 'ant' });
    const ctx = guest.mainContext;
  `;
  return {
    ffi: program(`
      const { callback, dlopen, FFIType } = require('ant:ffi');
      const call = dlopen(${filename}).define('ffi_through', {
        args: [FFIType.pointer, FFIType.int], returns: FFIType.void,
      });
      const target = callback({ args: [FFIType.int], returns: FFIType.void }, leaf);
      const through = kind => call(target, kind);
    `),
    addon: program(`
      const binding = require(${filename});
      const through = kind => binding.through(leaf, kind);
    `),
    registration: program(`
      const through = kind => process.dlopen({ exports: { onRegister: leaf, kind } }, ${filename});
    `),
    nested: program(`
      const binding = require(${filename});
      const middle = kind => binding.through(leaf, ${kinds - 1} - kind);
      const through = kind => binding.through(middle, ${kinds - 1} - kind);
    `),
    wasm: program(wasm),
    start: program(`
      let started = 0;
      const bytes = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0,
        1, 4, 1, 0x60, 0, 0, 2, 7, 1, 1, 109, 1, 104, 0, 0, 8, 1, 0]);
      const compiledModule = new WebAssembly.Module(bytes);
      const imports = { m: { h: () => { leaf(started); } } };
      const through = kind => { started = kind; new WebAssembly.Instance(compiledModule, imports); };
    `),
    guest: `
      ${isolate}
      ctx.global.setSync('leaf', new Callback(leaf));
      ctx.global.setSync('library', ${filename});
      const call = ctx.evalReferenceSync(\`
        const addon = { exports: {} };
        process.dlopen(addon, library);
        kind => addon.exports.through(leaf, kind)
      \`);
      ${program('const through = kind => call.applySync(undefined, [kind]);')}
      guest.dispose();
    `,
    host: `
      ${isolate}
      const binding = require(${filename});
      const call = ctx.evalReferenceSync('function reenter(kind) { leaf(kind); return kind; } reenter');
      const reenter = kind => call.applySync(undefined, [kind]);
      ctx.global.setSync('through', new Callback(kind => binding.through(reenter, kind)));
      ctx.evalSync(${JSON.stringify(program(''))});
      guest.dispose();
    `,
  };
}

const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-foreign-frames-'));
try {
  const library = path.join(directory, 'binding.node');
  const fixture = path.join(__dirname, 'fixtures/foreign-frames/binding.c');
  const flags = process.platform === 'darwin' ? ['-bundle', '-undefined', 'dynamic_lookup'] : ['-shared', '-fPIC'];
  const build = spawnSync('cc', [...flags, '-O2', fixture, '-o', library], { encoding: 'utf8', timeout: 30000 });
  assert.strictEqual(build.status, 0, build.stderr);

  const { kinds } = require(library);
  assert.ok(Number.isInteger(kinds) && kinds > 0);
  for (const [name, source] of Object.entries(programs(library, kinds))) {
    if (!process.versions.silverfir && (name === 'wasm' || name === 'start')) continue;
    const file = path.join(directory, name + '.cjs');
    fs.writeFileSync(file, source);
    const run = args => spawnSync(process.execPath, [...args, file], { encoding: 'utf8', timeout: 60000 });
    const compiled = run([]);
    const interpreted = run(['--jitless']);

    assert.strictEqual(interpreted.status, 0, `${name}: ${interpreted.stderr}`);
    assert.strictEqual(compiled.status, 0, `${name}: ${compiled.signal} ${compiled.stderr}`);
    assert.strictEqual(compiled.stdout, interpreted.stdout, `${name}: compiled stack differs from the interpreter's`);
    for (const caller of ['leaf', 'inner', 'outer'])
      assert.strictEqual(compiled.stdout.split(`at ${caller} (`).length - 1, kinds, `${name}: ${caller} is missing`);
  }
  console.log('stacks across foreign frames ok');
} finally {
  fs.rmSync(directory, { recursive: true, force: true });
}
