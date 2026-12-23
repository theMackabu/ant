import assert from 'node:assert/strict';
import vm from 'node:vm';

assert.equal(typeof CryptoKey, 'function');
assert.throws(() => new CryptoKey(), TypeError);
assert.throws(() => CryptoKey(), TypeError);

const key = await crypto.subtle.generateKey({ name: 'HMAC', hash: 'SHA-256' }, true, ['sign', 'verify']);
assert.ok(key instanceof CryptoKey);
assert.equal(Object.getPrototypeOf(key), CryptoKey.prototype);
assert.equal(Object.getPrototypeOf(CryptoKey.prototype), Object.prototype);
assert.equal(Object.prototype.toString.call(key), '[object CryptoKey]');
assert.equal(Object.getPrototypeOf(key.algorithm), Object.prototype);
assert.equal(Object.getPrototypeOf(key.algorithm.hash), Object.prototype);
assert.deepEqual(key.algorithm, { name: 'HMAC', length: 512, hash: { name: 'SHA-256' } });
assert.deepEqual(key.usages, ['sign', 'verify']);

const aes = await crypto.subtle.generateKey({ name: 'AES-GCM', length: 256 }, false, ['encrypt']);
assert.ok(aes instanceof CryptoKey);
assert.equal(Object.getPrototypeOf(aes.algorithm), Object.prototype);

const mac = await crypto.subtle.sign('HMAC', key, new Uint8Array(8));
assert.equal(await crypto.subtle.verify('HMAC', key, mac, new Uint8Array(8)), true);

assert.equal(vm.runInNewContext('typeof CryptoKey'), 'undefined');
console.log('ok');
