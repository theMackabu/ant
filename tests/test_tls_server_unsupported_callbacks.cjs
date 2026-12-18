const assert = require('node:assert');
const tls = require('node:tls');
const https = require('node:https');

const expected = { name: 'TypeError', message: /pskCallback/ };
assert.throws(() => tls.createServer({ pskCallback: () => {} }), expected);
assert.throws(() => https.createServer({ pskCallback: () => {} }), expected);

console.log('tls server unsupported callbacks test passed');
