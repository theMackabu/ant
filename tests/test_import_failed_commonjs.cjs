const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-failed-commonjs-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

function write(name, content) {
  fs.writeFileSync(path.join(root, name), content);
  return path.join(root, name);
}

const failed = async (file) => import(file).then(() => assert.fail('loaded'), (error) => error);
const required = (file) => { try { return require(file); } catch (error) { return error; } };

(async () => {
  globalThis.runs = 0;
  const bad = write('bad.cjs', "throw new Error('run ' + ++runs);");
  const first = await failed(bad);
  assert.strictEqual(first.message, 'run 1');
  assert.strictEqual(await failed(bad), first);
  assert.deepStrictEqual(await Promise.all([failed(bad), failed(bad)]), [first, first]);
  assert.strictEqual(runs, 1);

  assert.strictEqual(required(bad).message, 'run 2');
  assert.strictEqual(required(bad).message, 'run 3');
  assert.strictEqual(await failed(bad), first);

  runs = 0;
  const other = write('other.cjs', "throw new Error('run ' + ++runs);");
  assert.strictEqual(required(other).message, 'run 1');
  assert.strictEqual((await failed(other)).message, 'run 2');
  assert.strictEqual((await failed(other)).message, 'run 2');

  runs = 0;
  const nothing = write('nothing.cjs', 'runs++; throw undefined;');
  assert.strictEqual(await failed(nothing), undefined);
  assert.strictEqual(await failed(nothing), undefined);
  assert.strictEqual(runs, 1);

  globalThis.fails = true;
  const once = write('once.cjs', "if (fails) throw new Error('once'); module.exports = 'loaded';");
  const error = await failed(once);
  fails = false;
  assert.strictEqual(required(once), 'loaded');
  assert.strictEqual(required(once), 'loaded');
  assert.strictEqual(await failed(once), error);

  const good = write('good.cjs', 'module.exports = {};');
  assert.strictEqual((await import(good)).default, require(good));
  console.log('ok');
})();
