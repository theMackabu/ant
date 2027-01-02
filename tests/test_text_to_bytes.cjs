const assert = require('node:assert');
const crypto = require('node:crypto');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const zlib = require('node:zlib');
const { execFileSync, spawn, spawnSync } = require('node:child_process');
const { DatabaseSync } = require('node:sqlite');

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-text-to-bytes-'));
const file = path.join(dir, 'file');
const half = 'a\ud83db';
const fixed = 'a\ufffdb';
const hex = bytes => Buffer.from(bytes).toString('hex');
const clean = hex(fixed);

const encoded = [
  ['hex', '616263', '616263'],
  ['base64', 'YWJj', '616263'],
  ['base64url', '-_8', 'fbff'],
  ['latin1', 'a\xe9\u0100', '61e900'],
  ['utf16le', 'a\xe9', '6100e900'],
  ['utf8', 'a\xe9', '61c3a9'],
  ['utf8', half, clean],
  [null, half, clean],
  [undefined, half, clean]
];

async function withHandle(run) {
  const handle = await fs.promises.open(file, 'w');
  try {
    return await run(handle);
  } finally {
    await handle.close();
  }
}

function withFd(run) {
  const fd = fs.openSync(file, 'w');
  try {
    return run(fd);
  } finally {
    fs.closeSync(fd);
  }
}

const done = run => new Promise((resolve, reject) => run(error => (error ? reject(error) : resolve())));
const empty = () => fs.writeFileSync(file, '');

const writers = {
  writeFileSync: (text, encoding) => fs.writeFileSync(file, text, encoding),
  'writeFileSync with options': (text, encoding) => fs.writeFileSync(file, text, { encoding }),
  appendFileSync: (text, encoding) => (empty(), fs.appendFileSync(file, text, encoding)),
  writeFile: (text, encoding) => done(callback => fs.writeFile(file, text, encoding, callback)),
  'promises.writeFile': (text, encoding) => fs.promises.writeFile(file, text, encoding),
  'promises.appendFile': (text, encoding) => (empty(), fs.promises.appendFile(file, text, encoding)),
  'FileHandle.writeFile': (text, encoding) => withHandle(handle => handle.writeFile(text, encoding)),
  createWriteStream: (text, encoding) => done(callback => fs.createWriteStream(file, encoding).on('error', callback).end(text, callback))
};

const counted = {
  writeSync: (text, encoding) => withFd(fd => fs.writeSync(fd, text, null, encoding)),
  write: (text, encoding) => {
    const fd = fs.openSync(file, 'w');
    return new Promise((resolve, reject) => {
      fs.write(fd, text, null, encoding, (error, written) => {
        fs.closeSync(fd);
        if (error) reject(error);
        else resolve(written);
      });
    });
  },
  'FileHandle.write': (text, encoding) => withHandle(async handle => (await handle.write(text, null, encoding)).bytesWritten)
};

async function testFiles() {
  for (const [encoding, text, expected] of encoded) {
    for (const [name, write] of Object.entries(writers)) {
      await write(text, encoding);
      assert.equal(hex(fs.readFileSync(file)), expected, `${name} ${encoding}`);
    }
    for (const [name, write] of Object.entries(counted)) {
      assert.equal(await write(text, encoding), expected.length / 2, `${name} ${encoding} count`);
      assert.equal(hex(fs.readFileSync(file)), expected, `${name} ${encoding}`);
    }
  }

  for (const [name, write] of Object.entries(writers)) {
    await assert.rejects(async () => write('a', 'nope'), { code: 'ERR_INVALID_ARG_VALUE' }, name);
  }
  for (const [name, write] of Object.entries(counted)) {
    assert.equal(await write('a', 'nope'), 1, name);
    await assert.rejects(async () => write('abc', 'hex'), { code: 'ERR_INVALID_ARG_VALUE' }, name);
  }

  const bytes = Buffer.from('0123456789');
  withFd(fd => {
    assert.equal(fs.writeSync(fd, bytes, 2, 3), 3);
    assert.equal(fs.writeSync(fd, bytes, { offset: 8, length: 1, position: 1 }), 1);
    assert.equal(fs.writeSync(fd, 'xy', 4), 2);
    assert.throws(() => fs.writeSync(fd, bytes, 11), { name: 'RangeError' });
  });
  assert.equal(hex(fs.readFileSync(file)), hex('284\0xy'));
  assert.throws(() => fs.writeSync(987654, 'a'), { code: 'EBADF', syscall: 'write' });
}

function testFileNames() {
  const name = path.join(dir, `name${half}`);
  fs.writeFileSync(name, 'found');
  assert.equal(fs.readFileSync(path.join(dir, `name${fixed}`), 'utf8'), 'found');
  assert.equal(fs.existsSync(name), true);
  fs.renameSync(name, path.join(dir, `next${half}`));
  assert.ok(fs.readdirSync(dir).includes(`next${fixed}`));
  fs.mkdirSync(path.join(dir, `dir${half}`));
  const cwd = execFileSync(process.execPath, ['-p', 'process.cwd()'], { cwd: path.join(dir, `dir${half}`) });
  assert.equal(path.basename(cwd.toString().trim()), `dir${fixed}`);
}

function testCrypto() {
  const same = (run, name) => assert.equal(hex(run(half)), hex(run(fixed)), name);
  same(text => crypto.createHash('sha1').update(text).digest(), 'hash');
  same(text => crypto.createHmac('sha1', text).update(text, 'utf8').digest(), 'hmac');
  same(text => crypto.pbkdf2Sync(text, text, 1, 8, 'sha1'), 'pbkdf2');
  same(text => crypto.scryptSync(text, text, 8, { N: 2 }), 'scrypt');
  same(text => crypto.hash('sha1', text, 'buffer'), 'crypto.hash');
  same(text => {
    const cipher = crypto.createCipheriv('aes-128-ecb', Buffer.alloc(16), null);
    return Buffer.concat([cipher.update(text, 'utf8'), cipher.final()]);
  }, 'cipher');

  const hash = (data, encoding) => crypto.createHash('sha1').update(data, encoding).digest('hex');
  assert.equal(hash('a\xe9', 'utf16le'), hash(Buffer.from('a\xe9', 'utf16le')));
  assert.equal(hash('a\xe9', 'latin1'), hash(Buffer.from('a\xe9', 'latin1')));
  assert.equal(hash('6162zz', 'hex'), hash('ab'));
  assert.equal(hash('a', 'nope'), hash('a'));
  assert.throws(() => hash('abc', 'hex'), { code: 'ERR_INVALID_ARG_VALUE' });

  const expected = hash('a');
  for (const output of [undefined, 'hex', {}, { outputEncoding: 'hex' }]) assert.equal(crypto.hash('sha1', 'a', output), expected);
  assert.equal(crypto.hash('sha1', 'a', 'base64'), Buffer.from(expected, 'hex').toString('base64'));
  for (const output of ['buffer', { outputEncoding: 'buffer' }]) {
    assert.ok(Buffer.isBuffer(crypto.hash('sha1', 'a', output)));
    assert.equal(hex(crypto.hash('sha1', 'a', output)), expected);
  }
  for (const output of [null, 5, { outputEncoding: 5 }]) assert.throws(() => crypto.hash('sha1', 'a', output), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => crypto.hash('sha1', 'a', 'nope'), { code: 'ERR_INVALID_ARG_VALUE' });
}

async function testBodies() {
  const buffered = async body => hex(await body.arrayBuffer());
  assert.equal(await buffered(new Blob([half, { toString: () => half }])), clean + clean);
  assert.equal(new File([], half).name, fixed);
  assert.equal(await buffered(new Response(half)), clean);
  assert.equal(await buffered(new Response(half).clone()), clean);
  assert.equal(await new Response(half).text(), fixed);
  assert.equal(await buffered(new Response({ toString: () => half })), clean);
  assert.equal(await buffered(new Request('http://localhost', { method: 'POST', body: half })), clean);

  const form = new FormData();
  form.append(half, half);
  form.append('file', new Blob([]), half);
  assert.deepEqual([...form.keys()], [fixed, 'file']);
  assert.equal(form.get(half), fixed);
  assert.equal(form.get('file').name, fixed);

  for (const pack of ['gzip', 'deflate', 'brotliCompress']) {
    const unpack = { gzip: zlib.gunzipSync, deflate: zlib.inflateSync, brotliCompress: zlib.brotliDecompressSync }[pack];
    assert.equal(hex(unpack(zlib[`${pack}Sync`](half))), clean, pack);
  }
  assert.equal(zlib.crc32(half), zlib.crc32(fixed));

  const searched = Buffer.from(`x${fixed}`);
  assert.deepEqual([searched.indexOf(half), searched.lastIndexOf(half), searched.includes(half)], [1, 1, true]);

  const db = new DatabaseSync(':memory:');
  assert.equal(db.prepare('select hex(?) as bytes').get(half).bytes.toLowerCase(), clean);
  assert.equal(db.prepare(`select hex('${half}') as bytes`).get().bytes.toLowerCase(), clean);
  db.close();
}

async function testChildProcesses() {
  const print = 'process.stdout.write(Buffer.from(process.argv[1] + process.env.TEXT))';
  const env = { ...process.env, TEXT: half };
  assert.equal(hex(execFileSync(process.execPath, ['-e', print, half], { env })), clean + clean);
  assert.equal(hex(spawnSync(process.execPath, ['-e', 'process.stdin.pipe(process.stdout)'], { input: half }).stdout), clean);

  const child = spawn(process.execPath, ['-e', print, half], { env });
  const chunks = [];
  child.stdout.on('data', chunk => chunks.push(chunk));
  await new Promise(resolve => child.on('close', resolve));
  assert.equal(hex(Buffer.concat(chunks)), clean + clean);

  process.env.ANT_TEXT_TO_BYTES = half;
  assert.equal(process.env.ANT_TEXT_TO_BYTES, fixed);
}

(async () => {
  try {
    await testFiles();
    testFileNames();
    testCrypto();
    await testBodies();
    await testChildProcesses();
    console.log('text to bytes: ok');
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
})();
