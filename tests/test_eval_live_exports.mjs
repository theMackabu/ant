import assert from 'node:assert';
import byDefault, { limit, label, renamed, shared, twin, loose, declared, made, seenAtTop, fixed, codes, go, arrow, late, isolated, afterAwait, denied } from './fixtures/eval-live-exports.mjs';
import * as all from './fixtures/eval-live-exports.mjs';

const seen = () => [limit, label, renamed, shared, twin, byDefault, loose, declared()].join();
const listed = () => [all.limit, all.label, all.renamed, all.shared, all.twin, all.default, all.loose, all.declared()].join();

function check(name, inside) {
  assert.strictEqual(seen(), inside, name);
  assert.strictEqual(listed(), inside, name);
}

assert.deepStrictEqual([made, seenAtTop], [2, 2]);
for (let round = 0; round < 3; round++) {
  for (const run of [go, arrow]) for (const code of codes) {
    go('limit = 3; label = "x"; hidden = shared = loose = 1; declared = () => 1; 0');
    check(`${run.name}: ${code}`, run(code));
  }
}
for (let i = 0; i < 2000; i++) check('hot', go('limit = limit + 1; 0'));
check('late', late(77));
assert.strictEqual(limit, 77);
assert.strictEqual(isolated('limit = 5; 0', 1), 5);
assert.strictEqual(limit, 77);
check('after await', await afterAwait('limit = 80; shared = 81'));
assert.deepStrictEqual([limit, twin, byDefault], [80, 81, 81]);
assert.deepStrictEqual([denied(), fixed], ['TypeError', 5]);
console.log('ok');
