const assert = require('node:assert');
const path = require('node:path');

const calls = [];
const describe = (error, sites) => {
  calls.push(error);
  const [site] = sites;
  return `${error.name}: ${error.message} | ${site.isConstructor() ? 'new ' : ''}${site.getFunctionName()} ${path.basename(site.getFileName())}`;
};
const withPrepare = (prepare, run) => {
  const saved = Object.getOwnPropertyDescriptor(Error, 'prepareStackTrace');
  Object.defineProperty(Error, 'prepareStackTrace', typeof prepare === 'object' ? prepare : { value: prepare, configurable: true, writable: true });
  try {
    return run();
  } finally {
    delete Error.prepareStackTrace;
    if (saved) Object.defineProperty(Error, 'prepareStackTrace', saved);
  }
};
const file = path.basename(__filename);

function make(message) { return new Error(message); }
class Holder { constructor() { this.error = new TypeError('held'); } }

withPrepare(describe, () => {
  const error = make('lazy');
  assert.strictEqual(calls.length, 0, 'runs when the stack is read');
  assert.strictEqual(error.stack, `Error: lazy | make ${file}`);
  assert.strictEqual(error.stack, `Error: lazy | make ${file}`);
  assert.deepStrictEqual(calls, [error], 'runs once');

  assert.strictEqual(new Holder().error.stack, `TypeError: held | new Holder ${file}`);
  assert.match((() => { try { null.x; } catch (caught) { return caught.stack; } })(), /^TypeError: Cannot read .* \| null /);
  assert.match(new AggregateError([], 'many').stack, /^AggregateError: many/);

  const target = { name: 'Target', message: 'plain' };
  (function capturing() { Error.captureStackTrace(target); })();
  assert.strictEqual(target.stack, `Target: plain | capturing ${file}`);

  const written = make('written');
  written.stack = 'mine';
  assert.strictEqual(written.stack, 'mine');
});

const early = make('early'), formatted = make('formatted'), text = formatted.stack;
withPrepare(describe, () => {
  assert.strictEqual(early.stack, `Error: early | make ${file}`);
  assert.strictEqual(formatted.stack, text);
});

withPrepare((_, sites) => sites, () => {
  const sites = make('sites').stack;
  assert.ok(Array.isArray(sites));
  const [site] = sites;
  assert.strictEqual(site.getFunctionName(), 'make');
  assert.strictEqual(site.getScriptNameOrSourceURL(), site.getFileName());
  assert.ok(site.getLineNumber() > 0 && site.getColumnNumber() > 0);
  assert.deepStrictEqual([site.isNative(), site.isEval(), site.isAsync(), site.isPromiseAll(), site.getPromiseIndex()], [false, false, false, false, null]);
  assert.ok(String(site).startsWith('make (') && String(site).includes(`${file}:`));
  const [arrow] = (() => new Error('arrow'))().stack;
  assert.strictEqual(arrow.getFunctionName(), null);
  assert.ok(!String(arrow).includes('('));

  Error.stackTraceLimit = 1;
  const limited = make('limited');
  Error.stackTraceLimit = 10;
  assert.strictEqual(limited.stack.length, 1);
});

withPrepare(function () { return this === Error; }, () => assert.strictEqual(make('receiver').stack, true));
withPrepare(() => undefined, () => assert.strictEqual(make('nothing').stack, undefined));
withPrepare((error) => [typeof make('inner').stack, typeof error.stack].join(), () => assert.strictEqual(make('nested').stack, 'string,string'));

const failing = make('failing');
withPrepare(() => { throw new RangeError('refused'); }, () => {
  for (let i = 0; i < 2; i++) assert.throws(() => failing.stack, { name: 'RangeError', message: 'refused' });
});
assert.match(failing.stack, /^Error: failing\n/);
withPrepare({ configurable: true, get() { throw new EvalError('getter'); } }, () => assert.throws(() => make('getter').stack, { name: 'EvalError' }));

for (const value of [undefined, null, 5, 'text', {}]) withPrepare({ value, configurable: true, writable: true }, () => assert.match(make('default').stack, /^Error: default\n\s+at make/));

const { spawnSync } = require('node:child_process');
const { Worker } = require('node:worker_threads');
const refuse = "Error.prepareStackTrace = () => { throw new RangeError('refused'); };";
const run = (source) => spawnSync(process.execPath, ['-e', source], { encoding: 'utf8' });

const refused = run(`${refuse} setTimeout(() => { throw new Error('original'); }, 1);`);
assert.strictEqual(refused.status, 1);
assert.match(refused.stderr, /Error: original/);
assert.doesNotMatch(refused.stderr, /RangeError: refused/);
const custom = run("Error.prepareStackTrace = (error) => 'CUSTOM ' + error.message; setTimeout(() => { throw new Error('original'); }, 1);");
assert.match(custom.stderr, /CUSTOM original/);

const worker = new Worker(`${refuse} throw new Error('in worker');`, { eval: true });
worker.on('error', (error) => {
  assert.ok(error instanceof Error);
  assert.strictEqual(error.message, 'in worker');
  console.log('ok');
});
