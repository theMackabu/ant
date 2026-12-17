const assert = require('node:assert');
const http = require('node:http');

const invalidChar = { name: 'TypeError', code: 'ERR_INVALID_CHAR' };

for (const key of ['host', 'hostname']) {
  for (const value of ['example.com\0.invalid', '\0localhost', 'bad\r\nhost', 'host\n', 'bad host', 'bad/host']) {
    assert.throws(() => http.get({ [key]: value, port: 1 }), invalidChar);
    assert.throws(() => http.request('http://example.com/', { [key]: value }), invalidChar);
  }
}

assert.throws(() => http.request({ host: 'bad\0host', hostname: 'example.com', port: 1 }), invalidChar);
assert.throws(() => http.request({ host: 'example.com', hostname: 'bad\0host', port: 1 }), invalidChar);

console.log('http host validation test passed');
