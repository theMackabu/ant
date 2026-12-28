import assert from 'node:assert';
import { registerHooks } from 'node:module';

const seen = [];
registerHooks({
  resolve(specifier, context, next) {
    const result = next(specifier, context);
    if (result.url.includes('/esm-reexports/')) seen.push(specifier);
    return result;
  },
});

const outer = await import('./fixtures/esm-reexports/outer.mjs');
const { bump } = await import('./fixtures/esm-reexports/source.mjs');
bump();
assert.deepStrictEqual([outer.n, outer.count, outer.deep, outer.imported, outer.space.n], [1, 1, 1, 1, 1]);
assert.ok(seen.includes('./source.mjs'));

const both = await import('./fixtures/esm-reexports/both.mjs');
assert.strictEqual(Object.keys(both).join(), 'left,right,setShared,shared');

const { make } = await import('./fixtures/esm-reexports/helper.mjs');
assert.strictEqual(make().name(), '<base:3>');
console.log('ok');
