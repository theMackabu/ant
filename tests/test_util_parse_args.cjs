const { parseArgs } = require('node:util');

function assert(cond, msg) {
  if (!cond) throw new Error(msg);
}

let result = parseArgs({
  args: ['--prompt', 'hello', '-c', 'positional'],
  options: {
    prompt: { type: 'string', short: 'p' },
    continue: { type: 'boolean', short: 'c', default: false },
    format: { type: 'string', default: 'default' }
  },
  strict: false,
  allowPositionals: true
});

assert(result.values.prompt === 'hello', 'expected string long option');
assert(result.values.continue === true, 'expected boolean short option');
assert(result.values.format === 'default', 'expected default string option');
assert(Array.isArray(result.positionals), 'expected positionals array');
assert(result.positionals.length === 1 && result.positionals[0] === 'positional', 'expected positional passthrough');

result = parseArgs({
  args: ['-phello', '--format=json'],
  options: {
    prompt: { type: 'string', short: 'p' },
    format: { type: 'string' }
  },
  strict: false,
  allowPositionals: true
});

assert(result.values.prompt === 'hello', 'expected attached short string value');
assert(result.values.format === 'json', 'expected inline long string value');

result = parseArgs({ args: ['pos'], options: {}, strict: false });
assert(result.positionals.length === 1 && result.positionals[0] === 'pos', 'strict: false should allow positionals');

result = parseArgs({ args: ['pos'], strict: false, allowPositionals: null });
assert(result.positionals[0] === 'pos', 'allowPositionals: null should default to !strict');

function throws(config, msg) {
  let threw = false;
  try {
    parseArgs(config);
  } catch (err) {
    threw = err instanceof TypeError;
  }
  assert(threw, msg);
}

throws({ args: ['pos'], strict: false, allowPositionals: false }, 'explicit allowPositionals: false should throw');
throws({ args: ['pos'] }, 'positionals should throw by default');
throws({ args: ['pos'], strict: null }, 'strict: null should default to strict');
throws({ args: ['--nope'], strict: null, allowPositionals: true }, 'strict: null should reject unknown options');

const { execFileSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const probe = "console.log(JSON.stringify(require('node:util').parseArgs(CONFIG).positionals))";
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'parse-args-'));

try {
  for (const config of ['{ allowPositionals: true }', '{ args: null, allowPositionals: true }', '{ args: undefined, strict: false }']) {
    const source = probe.replace('CONFIG', config);
    const script = path.join(dir, 'probe.cjs');
    fs.writeFileSync(script, source);

    let out = execFileSync(process.execPath, [script, 'a', 'b'], { encoding: 'utf8' }).trim();
    assert(out === '["a","b"]', `script default args with ${config}: ${out}`);

    out = execFileSync(process.execPath, ['-e', source, 'a', 'b'], { encoding: 'utf8' }).trim();
    assert(out === '["a","b"]', `eval default args with ${config}: ${out}`);

    out = execFileSync(process.execPath, ['-p', source.slice('console.log('.length, -1), 'a', 'b'], { encoding: 'utf8' }).trim();
    assert(out === '["a","b"]', `print default args with ${config}: ${out}`);

    out = execFileSync(process.execPath, ['-r', script, '-e', '0', 'a', 'b'], { encoding: 'utf8' }).trim();
    assert(out === '["a","b"]', `preload default args with ${config}: ${out}`);
  }

  const mutated = "process.argv = ['x', 'y', 'c', 'd'];" + probe.replace('CONFIG', '{ allowPositionals: true }');
  const script = path.join(dir, 'mutated.cjs');
  fs.writeFileSync(script, mutated);
  const out = execFileSync(process.execPath, [script, 'a'], { encoding: 'utf8' }).trim();
  assert(out === '["c","d"]', `default args should read process.argv at call time: ${out}`);
} finally {
  fs.rmSync(dir, { recursive: true, force: true });
}

console.log('PASS');
