const assert = require('node:assert/strict');
const crypto = require('node:crypto');

const key = Buffer.alloc(32, 7);
const iv = Buffer.alloc(12, 2);
const text = 'The quick brown fox jumps over the lazy dog';

function sharedPrototypes() {
  const cases = [
    [() => crypto.createHash('sha256'), ['update', 'digest'], '[object Hash]'],
    [() => crypto.createHmac('sha256', 'key'), ['update', 'digest'], '[object Hmac]'],
    [() => crypto.createCipheriv('aes-256-gcm', key, iv), ['update', 'final', 'setAAD', 'getAuthTag', 'setAuthTag', 'setAutoPadding'], '[object Object]'],
  ];

  for (const [create, methods, tag] of cases) {
    const first = create();
    const second = create();
    const proto = Object.getPrototypeOf(first);

    assert.equal(proto, Object.getPrototypeOf(second));
    assert.equal(Object.getPrototypeOf(proto), Object.prototype);
    assert.deepEqual(Reflect.ownKeys(first), []);
    assert.equal(Object.prototype.toString.call(first), tag);

    for (const name of methods) {
      assert.equal(typeof proto[name], 'function');
      assert.equal(proto[name].name, name);
      assert.equal(Object.getOwnPropertyDescriptor(proto, name).enumerable, false);
    }
  }

  assert.equal(
    Object.getPrototypeOf(crypto.createCipheriv('aes-256-gcm', key, iv)),
    Object.getPrototypeOf(crypto.createDecipheriv('aes-256-gcm', key, iv)),
  );
}

function finishedStates() {
  const hash = crypto.createHash('sha1');
  const { update, digest } = hash;

  assert.equal(hash.update('a'), hash);
  assert.equal(hash.digest('hex'), '86f7e437faa5a7fce15d1ddcb9eaeaea377667b8');
  assert.throws(() => hash.update('b'), /Invalid Hash state/);
  assert.throws(() => hash.digest(), /Invalid Hash state/);
  assert.throws(() => update('x'), /Invalid Hash state/);
  assert.throws(() => digest.call({}), /Invalid Hash state/);
  assert.throws(() => crypto.createHmac('sha1', 'k').update.call(hash, 'x'), /Invalid Hmac state/);

  const hmac = crypto.createHmac('sha256', 'key');
  hmac.update(text);
  assert.equal(hmac.digest('hex'), 'f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8');
  assert.throws(() => hmac.digest(), /Invalid Hmac state/);
}

function convertedInputs() {
  const viaObject = { toString: () => 'obj' };
  assert.equal(crypto.createHash('sha256').update(12345).digest('hex'), crypto.createHash('sha256').update('12345').digest('hex'));
  assert.equal(crypto.createHash('sha256').update(viaObject).digest('hex'), crypto.createHash('sha256').update('obj').digest('hex'));
  assert.equal(crypto.hash('sha1', 42, 'hex'), crypto.hash('sha1', '42', 'hex'));
  assert.equal(crypto.createHmac('sha1', 99).update('x').digest('hex'), crypto.createHmac('sha1', '99').update('x').digest('hex'));
  assert.deepEqual(crypto.pbkdf2Sync(123, 456, 2, 16, 'sha1'), crypto.pbkdf2Sync('123', '456', 2, 16, 'sha1'));
  assert.throws(() => crypto.createHash('x'.repeat(200)), /Unsupported hash algorithm/);
}

function detachedInputs() {
  const detaching = buffer => ({ toString() { buffer.transfer(); return 'sha256'; } });

  const password = new Uint8Array(new ArrayBuffer(16)).fill(1);
  assert.throws(() => crypto.pbkdf2Sync(password, 'salt', 1, 16, detaching(password.buffer)), /detached/);

  const cipherKey = new Uint8Array(new ArrayBuffer(32)).fill(3);
  const ivSource = { toString() { cipherKey.buffer.transfer(); return '0123456789abcdef'; } };
  assert.throws(() => crypto.createCipheriv('aes-256-cbc', cipherKey, ivSource), /detached/);

  const scryptSalt = new Uint8Array(new ArrayBuffer(8)).fill(5);
  const options = { get N() { scryptSalt.buffer.transfer(); return 2; }, r: 1, p: 1 };
  assert.throws(() => crypto.scryptSync('password', scryptSalt, 16, options), /detached/);
}

async function detachedWebCrypto() {
  const { subtle } = globalThis.crypto;
  const data = new TextEncoder().encode(text);

  const hmacKey = await subtle.importKey('raw', key, { name: 'HMAC', hash: 'SHA-256' }, false, ['sign', 'verify']);
  const signature = new Uint8Array(await subtle.sign('HMAC', hmacKey, data));
  const detachSignature = { toString() { signature.buffer.transfer(); return text; } };
  assert.equal(await subtle.verify('HMAC', hmacKey, signature.slice(), data), true);
  assert.equal(await subtle.verify('HMAC', hmacKey, signature, detachSignature), false);

  const aesKey = await subtle.importKey('raw', key, 'AES-GCM', false, ['encrypt', 'decrypt']);
  const nonce = new Uint8Array(new ArrayBuffer(12)).fill(9);
  const params = { name: 'AES-GCM', iv: nonce, get tagLength() { nonce.buffer.transfer(); return 128; } };
  await assert.rejects(subtle.encrypt(params, aesKey, data), /AES-GCM input was detached/);

  const plain = { name: 'AES-GCM', iv: new Uint8Array(12).fill(9) };
  const sealed = await subtle.encrypt(plain, aesKey, data);
  assert.equal(sealed.byteLength, data.length + 16);
  assert.deepEqual(new Uint8Array(await subtle.decrypt(plain, aesKey, sealed)), data);
  assert.equal((await subtle.encrypt(plain, aesKey, new Uint8Array(0))).byteLength, 16);
  assert.equal((await subtle.decrypt(plain, aesKey, await subtle.encrypt(plain, aesKey, new Uint8Array(0)))).byteLength, 0);
  await assert.rejects(subtle.encrypt({ ...plain, tagLength: 4 }, aesKey, data), /Invalid AES-GCM tagLength/);
  await assert.rejects(subtle.encrypt({ ...plain, tagLength: 136 }, aesKey, data), /Invalid AES-GCM tagLength/);

  const baseKey = await subtle.importKey('raw', data, 'PBKDF2', false, ['deriveBits']);
  const salt = new Uint8Array(new ArrayBuffer(8)).fill(4);
  const derive = { name: 'PBKDF2', salt, iterations: 2, get hash() { salt.buffer.transfer(); return 'SHA-256'; } };
  await assert.rejects(subtle.deriveBits(derive, baseKey, 128), /PBKDF2 salt was detached/);

  await assert.rejects(subtle.deriveBits({ name: 'PBKDF2', salt: new Uint8Array(8), iterations: 2, hash: 'SHA-256' }, baseKey, '128'), /multiple of 8/);
}

(async () => {
  sharedPrototypes();
  finishedStates();
  convertedInputs();
  detachedInputs();
  await detachedWebCrypto();
  console.log('crypto-instances:ok');
})().catch(error => {
  console.error(error);
  process.exit(1);
});
