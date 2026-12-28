const assert = require('node:assert');
const fs = require('node:fs');
const { registerHooks } = require('node:module');
const os = require('node:os');
const path = require('node:path');

const dir = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-require-cache-import-')));
let files = 0, runs = 0;
globalThis.nextRun = () => ++runs;

function file(source = 'module.exports = { run: nextRun() };', extension = 'cjs') {
  const name = path.join(dir, `module-${++files}.${extension}`);
  fs.writeFileSync(name, source);
  return name;
}

async function main() {
  const removed = file(), first = require(removed);
  delete require.cache[removed];
  const [fresh, again] = await Promise.all([import(removed), import(removed)]);
  assert.notStrictEqual(fresh.default, first);
  assert.strictEqual(fresh, again);
  assert.strictEqual(require(removed), fresh.default);

  const reloaded = file(), old = require(reloaded);
  delete require.cache[reloaded];
  const latest = require(reloaded);
  assert.notStrictEqual(latest, old);
  assert.strictEqual((await import(reloaded)).default, latest);

  const imported = file(), kept = require(imported), namespace = await import(imported);
  assert.strictEqual(namespace.default, kept);
  delete require.cache[imported];
  assert.notStrictEqual(require(imported), kept);
  assert.strictEqual(await import(imported), namespace);

  const edited = file('exports.before = 1;');
  require(edited);
  delete require.cache[edited];
  fs.writeFileSync(edited, 'exports.after = 2;');
  const { before, after } = await import(edited);
  assert.deepStrictEqual([before, after], [undefined, 2]);

  const faked = file();
  require(faked);
  require.cache[faked] = { id: faked, exports: { fake: true }, loaded: true };
  assert.deepStrictEqual((await import(faked)).default, { fake: true });

  const target = file(), stale = require(target);
  delete require.cache[target];
  const importer = await import(file(`export { default } from ${JSON.stringify(target)};`, 'mjs'));
  assert.notStrictEqual(importer.default, stale);
  assert.strictEqual(importer.default, require(target));

  const json = file('{ "value": 1 }', 'json'), parsed = require(json);
  delete require.cache[json];
  const { default: reparsed } = await import(json, { with: { type: 'json' } });
  assert.notStrictEqual(reparsed, parsed);
  assert.deepStrictEqual(reparsed, { value: 1 });

  const failing = file('if (globalThis.fails) throw new RangeError("failed"); module.exports = { run: nextRun() };');
  require(failing);
  delete require.cache[failing];
  globalThis.fails = true;
  assert.throws(() => require(failing), RangeError);
  globalThis.fails = false;
  assert.strictEqual((await import(failing)).default, require(failing));

  const hooked = file(), unhooked = require(hooked);
  delete require.cache[hooked];
  registerHooks({ load: (url, context, next) => next(url, context) });
  assert.notStrictEqual((await import(hooked)).default, unhooked);
}

main().then(() => console.log('ok')).finally(() => fs.rmSync(dir, { recursive: true, force: true }));
