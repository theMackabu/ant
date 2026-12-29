import assert from 'node:assert';
import { AsyncLocalStorage } from 'node:async_hooks';

const ROUNDS = 1500;
const settled = Promise.resolve(1), store = new AsyncLocalStorage();
const later = (value, fail) => {
  let go, stop;
  const promise = new Promise((resolve, reject) => { go = resolve; stop = reject; });
  Promise.resolve().then(() => (fail ? stop(value) : go(value)));
  return promise;
};
const settle = (value, kind) => (kind === 0 ? value : kind === 1 ? Promise.resolve(value) : later(value));

async function operands(x, kind) {
  return x * 2 + (await settle(x, kind)) * 3 - Math.max(x, await settle(4, kind), 1);
}

async function caught(x, kind) {
  let log = '';
  try {
    log += await settle('a', kind);
    if (x % 2) await later(new Error('late'), true);
    else throw new Error('here');
  } catch (error) {
    log += error.message + (await settle('b', kind));
  } finally {
    log += await settle('c', kind);
  }
  return log;
}

async function returnsFromFinally(x, kind) {
  for (let i = 0; i < 3; i++) {
    try {
      if (await settle(i === x % 3, kind)) return 'try';
      if (i === 1) continue;
    } finally {
      await settle(0, kind);
      if (x % 5 === 0) return 'finally' + i;
    }
  }
  return 'end';
}

async function nestedHandlers(kind) {
  const log = [];
  try {
    try {
      await settle(0, kind);
      await Promise.reject(new Error('inner'));
    } finally {
      log.push(await settle('f', kind));
    }
  } catch (error) {
    log.push(error.message);
  }
  return log.join();
}

async function captures(x, kind) {
  let total = x;
  const add = (by) => (total += by), read = () => total;
  add(1);
  await settle(0, kind);
  add(1);
  for (let i = 0; i < 3; i++) {
    const each = () => i;
    await settle(0, kind);
    add(each());
  }
  total++;
  return [total, read()];
}

async function seesArguments(a, b) {
  const before = arguments.length;
  a = 10;
  await settled;
  arguments[1] = 7;
  await settled;
  return [before, arguments[0], a, b, arguments[1]];
}

const writesArguments = new Function('settle', 'kind', `return async function (a, b) {
  arguments[0] = await settle(b, kind);
  a += 1;
  const first = arguments[0];
  arguments[1] = await settle(a * 2, kind);
  b += 1;
  await settle(0, kind);
  return [a, b, first, arguments[0], arguments[1]];
}`);

async function strictArguments(a) {
  'use strict';
  const kept = arguments;
  await settled;
  a++;
  return [kept[0], a, kept.length];
}

async function context(id, kind) {
  return store.run(id, async () => {
    const seen = [store.getStore()];
    await settle(0, kind);
    seen.push(store.getStore());
    try { await later(0, true); } catch { seen.push(store.getStore()); }
    return seen.every((value) => value === id);
  });
}

async function* steps(log) {
  try {
    let got = yield 1;
    while (true) {
      try {
        await settled;
        got = yield got * 2;
      } catch (error) {
        log.push('caught ' + error);
        got = 5;
      }
    }
  } finally {
    await settled;
    log.push('closed');
  }
}

async function drives() {
  const log = [], it = steps(log), out = [];
  out.push((await it.next()).value, (await it.next(3)).value, (await it.throw('x')).value, (await it.next(4)).value);
  const end = await it.return('r');
  return [...out, end.value, end.done, ...log];
}

async function loops() {
  let sum = 0;
  outer: for await (const x of [1, later(2), Promise.resolve(3), 4]) {
    for (let i = 0; i < 2; i++) {
      if (x === 3) continue outer;
      sum += await settle(x, i);
    }
  }
  return sum;
}

function named(depth) {
  if (!depth) return new Error('trace').stack;
  const stack = named(depth - 1);
  return stack;
}
async function traced(kind) {
  await settle(0, kind);
  const first = named(1);
  await settle(0, kind);
  return [first, named(1)];
}

async function manyLocals(x) {
  const a = x, b = x + 1, c = [x], d = `${x}`, e = { x }, f = x / 2, g = -x, h = x > 3;
  await settled;
  const i = a + b + c[0] + d.length + e.x + f + g + (h ? 1 : 0);
  await later(0);
  return i + a + b + c.length + e.x;
}

async function thenables(x) {
  const own = { then(resolve) { resolve(x); } }, plain = { x };
  return (await own) + (await plain).x;
}

const writes = [0, 1, 2].map((kind) => writesArguments(settle, kind));
for (let i = 0; i < ROUNDS; i++) {
  const kind = i % 3;
  assert.strictEqual(await operands(i, kind), i * 5 - Math.max(i, 4));
  assert.strictEqual(await caught(i, kind), i % 2 ? 'alatebc' : 'aherebc');
  assert.strictEqual(await returnsFromFinally(i, kind), i % 5 === 0 ? 'finally0' : 'try');
  assert.strictEqual(await nestedHandlers(kind), 'f,inner');
  assert.deepStrictEqual(await captures(i, kind), [i + 6, i + 6]);
  assert.deepStrictEqual(await seesArguments(1, 2), [2, 1, 10, 2, 7]);
  assert.deepStrictEqual(await strictArguments(1), [1, 2, 1]);
  assert.deepStrictEqual(await writes[kind](1, 5), [6, 13, 6, 6, 13]);
  assert.strictEqual(await context(i, kind), true);
  assert.strictEqual(store.getStore(), undefined);
  assert.strictEqual(await loops(), 14);
  assert.strictEqual(await thenables(i), i * 2);
  const f = i / 2, sum = i + (i + 1) + i + `${i}`.length + i + f - i + (i > 3 ? 1 : 0);
  assert.strictEqual(await manyLocals(i), sum + i + (i + 1) + 1 + i);
  if (i % 10) continue;
  assert.deepStrictEqual(await drives(), [1, 6, 10, 8, 'r', true, 'caught x', 'closed']);
  for (const stack of await traced(kind)) assert.match(stack, /named[^]*named[^]*traced/);
}

let running = 0;
async function parallel(id) {
  let total = 0;
  for (let i = 0; i < 40; i++) {
    running++;
    total += await settle(id, i % 3);
    if (i % 7 === 0) await parallelInner(id, i);
    running--;
  }
  return total;
}
async function parallelInner(id, i) {
  const kept = { id, i };
  await later(0);
  assert.deepStrictEqual(kept, { id, i });
}
assert.deepStrictEqual(await Promise.all(Array.from({ length: 50 }, (_, id) => parallel(id))), Array.from({ length: 50 }, (_, id) => id * 40));
assert.strictEqual(running, 0);
console.log('ok');
