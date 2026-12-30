const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { Worker, isMainThread, parentPort } = require('node:worker_threads');

const storage = localStorage;

if (!isMainThread) {
  const before = storage.getItem('who');
  storage.setItem('who', 'worker');
  parentPort.postMessage(before);
} else {
  for (const use of [() => storage.setItem('a', 'b'), () => storage.getItem('a'), () => storage.length]) assert.throws(use, /file path/);

  const folder = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-storage-'));
  const first = path.join(folder, 'first.json'), second = path.join(folder, 'second.json');
  const saved = (file) => JSON.parse(fs.readFileSync(file, 'utf8'));
  process.on('exit', () => fs.rmSync(folder, { recursive: true, force: true }));

  storage.setFile(first);
  assert.strictEqual(storage.length, 0);

  const items = [
    [5, 6, '5', '6'], [null, undefined, 'null', 'undefined'], [{ toString: () => 'object' }, [1, 2], 'object', '1,2'], ['', '', '', ''],
    ['é€😀', '😀', 'é€😀', '😀'], ['with\0null', 'a\0b', 'with\0null', 'a\0b'], ['"\\\n\t/', '\u0001\u007f', '"\\\n\t/', '\u0001\u007f'],
    ['half \ud83d', '😀'.slice(0, 1), 'half \ud83d', '\ud83d'],
  ];
  for (const [key, value] of items) storage.setItem(key, value);
  const check = () => {
    assert.strictEqual(storage.length, items.length);
    items.forEach(([, , name, text], index) => {
      assert.strictEqual(storage.getItem(name), text);
      assert.strictEqual(storage.key(index), name);
    });
  };
  check();
  assert.deepStrictEqual(saved(first), Object.fromEntries(items.map(([, , name, text]) => [name, text])));

  storage.setFile(first);
  check();
  storage.setItem('5', 'changed');
  assert.strictEqual(storage.length, items.length);
  assert.ok(storage.key(0) === '5' && storage.getItem(5) === 'changed');
  storage.removeItem(5);
  assert.strictEqual(storage.getItem('5'), null);
  assert.ok(!('5' in saved(first)));

  storage.setFile(second);
  assert.strictEqual(storage.length, 0);
  storage.setItem('only', 'second');
  assert.deepStrictEqual(saved(second), { only: 'second' });
  assert.strictEqual(Object.keys(saved(first)).length, items.length - 1);

  fs.writeFileSync(first, '{ "text": "kept", "number": 5, "list": [1], "text2": "kept too" }');
  storage.setFile(first);
  assert.strictEqual(storage.length, 2);
  for (const broken of ['', '{ "a": ', '[1, 2]', '"text"']) {
    fs.writeFileSync(second, broken);
    storage.setFile(second);
    assert.strictEqual(storage.length, 0);
  }

  for (const index of [0, 100, -1]) assert.strictEqual(storage.key(index), null);
  assert.throws(() => storage.setItem(Symbol('key'), 1), TypeError);
  assert.throws(() => storage.setItem('key', { toString() { throw new RangeError('stop'); } }), RangeError);
  assert.throws(() => storage.setItem('key'), TypeError);
  assert.throws(() => storage.setFile(5), TypeError);
  storage.clear();
  assert.strictEqual(fs.readFileSync(second, 'utf8'), '{}');

  const missing = path.join(folder, 'missing', 'x.json');
  storage.setFile(missing);
  assert.strictEqual(storage.getItem('a'), null);
  storage.removeItem('a');
  for (const write of [() => storage.setItem('a', '1'), () => storage.removeItem('a'), () => storage.clear()])
    assert.throws(write, { name: 'Error', code: 'ENOENT', syscall: 'open', path: missing });

  storage.setFile(folder);
  assert.throws(() => storage.setItem('a', '1'), { code: process.platform === 'win32' ? 'EACCES' : 'EISDIR' });
  assert.strictEqual(storage.getItem('a'), '1');

  storage.setFile(second);
  if (process.platform !== 'win32') {
    const file = (name) => path.join(folder, name);
    const save = (name) => {
      storage.setFile(file(name));
      storage.setItem('new', '2');
      assert.deepStrictEqual(saved(file(name)), { old: '1', new: '2' }, name);
    };
    for (const mode of [0o600, 0o644, 0o664]) {
      fs.writeFileSync(file('mode'), '{"old":"1"}');
      fs.chmodSync(file('mode'), mode);
      save('mode');
      assert.strictEqual(fs.statSync(file('mode')).mode & 0o777, mode);
    }

    fs.writeFileSync(file('target'), '{"old":"1"}');
    fs.symlinkSync('target', file('link'));
    save('link');
    assert.ok(fs.lstatSync(file('link')).isSymbolicLink());
    assert.deepStrictEqual(saved(file('target')), { old: '1', new: '2' });

    fs.writeFileSync(file('hard'), '{"old":"1"}');
    fs.linkSync(file('hard'), file('same'));
    save('hard');
    assert.deepStrictEqual(saved(file('same')), { old: '1', new: '2' });

    fs.writeFileSync(file('stale'), '{"old":"1"}');
    fs.writeFileSync(file(`stale.${process.pid}.tmp`), 'left over');
    save('stale');
    assert.deepStrictEqual(fs.readdirSync(folder).filter((name) => name.endsWith('.tmp')), []);

    fs.writeFileSync(file('whole'), '{"old":"1"}');
    const limited = spawnSync('/bin/sh', ['-c', `trap '' XFSZ; ulimit -f 8; exec "$0" -e "$1"`, process.execPath, `
      localStorage.setFile(${JSON.stringify(file('whole'))});
      try { localStorage.setItem('big', 'x'.repeat(20000)); } catch (error) { console.log(error.code, error.syscall); }
    `], { encoding: 'utf8' });
    assert.strictEqual(limited.stdout.trim(), 'EFBIG write');
    assert.deepStrictEqual(saved(file('whole')), { old: '1' });
    storage.setFile(second);
  }

  storage.setItem('who', 'main');
  new Worker(__filename).once('message', (before) => {
    assert.strictEqual(before, 'main');
    assert.strictEqual(storage.getItem('who'), 'worker');
    assert.deepStrictEqual(saved(second), { who: 'worker' });
    console.log('ok');
  });
}
