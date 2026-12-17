const assert = require('node:assert');

const OUTER_LENGTH = 94046, VIA_STRING_LENGTH = 77998, CHECKSUM = -1949494334;
const checksum = text => { let h = 0; for (let i = 0; i < text.length; i++) h = (Math.imul(h, 31) + text.charCodeAt(i)) | 0; return h; };
const big = 'ab-'.repeat(4000);
const expectedInner = big.replace(/b/g, 'BB');

function nested(depth, text) {
  if (depth === 0) return text.replace(/a/g, 'AAAA');
  return text.replace(/-/g, (m, index) => (index % 300 === 2 ? nested(depth - 1, 'a-a'.repeat(50)).length : m));
}

const outer = big.replace(/a(b)/g, (m, b, index) => {
  if (index === 0) return big.replace(/b/g, 'BB');
  if (index === 3) return 'x'.repeat(70000);
  if (index % 999 === 0) return nested(3, 'q-'.repeat(900)).slice(0, 5);
  return b;
});
assert.strictEqual(outer.length, OUTER_LENGTH);
assert.ok(outer.startsWith(expectedInner.slice(0, 50)));

const viaString = big.replaceAll('b', (m, index) => (index === 1 ? big.replaceAll('a', 'AA') : index === 4 ? 'y'.repeat(50000).replace('y', () => 'z'.replaceAll('z', 'w')) : m));
assert.strictEqual(viaString.length, VIA_STRING_LENGTH);

for (let round = 0; round < 3; round++) {
  assert.throws(() => big.replace(/a/g, (m, index) => { if (index > 30) throw new RangeError('stop'); return 'long'.repeat(100); }), RangeError);
  assert.throws(() => big.replaceAll('a', (m, index) => { if (index > 30) throw new TypeError('stop'); return big.replace(/b/, 'c'); }), TypeError);
  assert.strictEqual('a1b2'.replace(/\d/g, d => d * 2), 'a2b4');
  assert.strictEqual('a1b2'.replaceAll('1', '$&$&'), 'a11b2');
}

class Loud extends RegExp { exec(s) { const r = super.exec(s); if (r) 'zz'.replace(/z/g, 'yy'); return r; } }
assert.strictEqual('a-b-c'.replace(new Loud('-', 'g'), m => 'q'.replace(/q/, '<$&>')), 'a<q>b<q>c');
assert.strictEqual('a-b-c'.replace(new Loud('(-)', 'g'), '[$1]'), 'a[-]b[-]c');

const many = 'k=v;'.repeat(5000);
let count = 0;
const rebuilt = many.replace(/(k)=(v);/g, (m, k, v) => { count++; return count % 500 === 0 ? many.replace(/(k)=(v);/g, (a, x, y) => y + x).slice(0, 4) : v + '=' + k + ';'; });
assert.strictEqual(count, 5000);
assert.strictEqual(rebuilt.length, many.length);
assert.strictEqual(checksum(outer) + checksum(viaString) + checksum(rebuilt), CHECKSUM);

console.log('regexp replace reentrancy ok');
