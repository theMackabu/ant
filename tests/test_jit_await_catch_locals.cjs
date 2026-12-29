const assert = require('node:assert');

const later = (value, fail) => new Promise((resolve, reject) => {
  Promise.resolve().then(() => (fail ? reject(value) : resolve(value)));
});

async function overwritten(x, fail) {
  let v = 1;
  try {
    for (let i = 0; i < 5; i++) v = (x * x) ^ ((await later(v + i, fail && i === 3)) | 0);
  } catch {
    return ['caught', v];
  }
  return ['done', v];
}
function expected(x, fail) {
  let v = 1;
  for (let i = 0; i < 5; i++) {
    if (fail && i === 3) return ['caught', v];
    v = (x * x) ^ ((v + i) | 0);
  }
  return ['done', v];
}

async function retries(id) {
  const seen = [];
  let last = 'none';
  for (let i = 0; i < 4; i++) {
    try {
      last = await later(`${id}:${i}`, i < 3 && i !== 1);
    } catch {
      seen.push(last);
    } finally {
      seen.push(i);
    }
  }
  return [last, ...seen].join();
}

async function afterwards(x, fail) {
  let state = 'before', other = x;
  try {
    await later(0, false);
    if (fail) null.x;
    state = 'after';
    other = x + 1;
  } catch {
    other *= 2;
  }
  return `${state} ${other}`;
}

async function nested(x, fail) {
  let a = x, b = x;
  try {
    try {
      a = await later(x + 1, fail);
      b = await later(x + 2, !fail);
    } finally {
      a += 10;
    }
  } catch {
    return a * 100 + b;
  }
  return -1;
}

(async () => {
  for (let r = 0; r < 6000; r++) {
    const x = r % 9, fail = r % 3 === 1;
    assert.deepStrictEqual(await overwritten(x, fail), expected(x, fail), `round ${r}`);
    if (r % 2) continue;
    assert.strictEqual(await retries(r), `${r}:3,none,0,1,${r}:1,2,3`, `round ${r}`);
    assert.strictEqual(await afterwards(x, fail), fail ? `before ${x * 2}` : `after ${x + 1}`, `round ${r}`);
    assert.strictEqual(await nested(x, fail), fail ? (x + 10) * 100 + x : (x + 11) * 100 + x, `round ${r}`);
  }
  console.log('ok');
})();
