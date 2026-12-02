import assert from 'node:assert';

const thenable = (value) => ({ then(resolve) { resolve(value); } });
const rejecting = (error) => ({ then(_, reject) { reject(error); } });
const asyncIterable = (next, extra = {}) => ({ [Symbol.asyncIterator]() { return { next, ...extra }; } });

async function collect(iterable, limit = 16) {
  const out = [];
  for await (const value of iterable) {
    out.push(value);
    assert.ok(out.length <= limit, 'for await did not terminate');
  }
  return out;
}

{
  let n = 0;
  assert.deepStrictEqual(await collect(asyncIterable(() => thenable({ value: ++n, done: n > 2 }))), [1, 2]);
}

{
  let n = 0;
  const proxied = () => new Proxy(Promise.resolve({ value: ++n, done: n > 2 }), {
    get(target, key) {
      const value = Reflect.get(target, key);
      return typeof value === 'function' ? value.bind(target) : value;
    },
  });
  assert.deepStrictEqual(await collect(asyncIterable(proxied)), [1, 2]);
}

{
  const wrapped = new WeakMap();
  const unwrap = (value) => wrapped.get(value) ?? value;
  const wrap = (value) => {
    if ((typeof value !== 'object' && typeof value !== 'function') || value === null || wrapped.has(value)) return value;
    const proxy = new Proxy(value, {
      get: (target, key) => wrap(Reflect.get(target, key)),
      apply: (target, self, args) => wrap(target.apply(unwrap(self), args.map(unwrap).map((arg) => typeof arg === 'function' ? wrap(arg) : arg))),
    });
    wrapped.set(proxy, value);
    return proxy;
  };
  async function* entries() { yield { name: 'a' }; yield { name: 'b' }; }
  const api = wrap({ entries });
  assert.deepStrictEqual((await collect(api.entries())).map((entry) => entry.name), ['a', 'b']);
}

{
  let n = 0;
  const settled = Promise.resolve(5);
  const out = await collect(asyncIterable(() => ({ value: settled, done: ++n > 1 })));
  assert.strictEqual(out[0], settled);
}

await assert.rejects(collect(asyncIterable(() => 3)), TypeError);
await assert.rejects(collect(asyncIterable(() => thenable(3))), TypeError);
await assert.rejects(collect(asyncIterable(() => rejecting(new RangeError('next')))), RangeError);
await assert.rejects(collect(asyncIterable(() => ({ get then() { throw new RangeError('then'); } }))), RangeError);

{
  let returned = 0;
  const iterable = asyncIterable(() => { throw new RangeError('next'); }, { return() { returned++; return {}; } });
  await assert.rejects(collect(iterable), RangeError);
  assert.strictEqual(returned, 0);
}

{
  let returned = 0;
  const iterable = asyncIterable(() => thenable({ value: 1, done: false }), { return() { returned++; return thenable({}); } });
  for await (const value of iterable) { assert.strictEqual(value, 1); break; }
  assert.strictEqual(returned, 1);
}

assert.deepStrictEqual(await collect(new Set([thenable('a'), Promise.resolve('b'), 'c'])), ['a', 'b', 'c']);
assert.deepStrictEqual(await collect((function* () { yield thenable('x'); yield 'y'; })()), ['x', 'y']);

{
  const plain = { plain: true };
  assert.deepStrictEqual(await collect(new Set([plain])), [plain]);
}

{
  let closed = 0;
  const iterable = {
    [Symbol.iterator]() {
      return {
        next: () => ({ value: rejecting(new RangeError('value')), done: false }),
        return() { closed++; return {}; },
      };
    },
  };
  await assert.rejects(collect(iterable), RangeError);
  assert.strictEqual(closed, 1);
}

{
  async function* delegate() { yield* [thenable('a'), Promise.resolve('b'), 'c']; }
  assert.deepStrictEqual(await collect(delegate()), ['a', 'b', 'c']);
}

{
  async function* delegate() {
    try { yield* [rejecting(new RangeError('inner'))]; } catch (error) { yield error.constructor.name; }
  }
  assert.deepStrictEqual(await collect(delegate()), ['RangeError']);
}

{
  const order = [];
  function* inner() { try { yield rejecting(new RangeError('inner')); } finally { order.push('closed'); } }
  async function* delegate() { yield* inner(); }
  await assert.rejects(collect(delegate()), RangeError);
  assert.deepStrictEqual(order, ['closed']);
}

{
  async function* once() { yield 1; }
  assert.deepStrictEqual(await once().return(thenable('early')), { value: 'early', done: true });
  await assert.rejects(once().return(Promise.reject(new RangeError('early'))), RangeError);

  const finished = once();
  await finished.next();
  await finished.next();
  assert.deepStrictEqual(await finished.return(Promise.resolve(7)), { value: 7, done: true });
  assert.deepStrictEqual(await once().return(9), { value: 9, done: true });
}

{
  const order = [];
  async function* guarded() {
    try { yield 1; } catch (error) { order.push(error.constructor.name); } finally { order.push('finally'); }
  }

  const resolved = guarded();
  await resolved.next();
  const returned = resolved.return(new Promise((resolve) => setTimeout(() => resolve('late'), 2)));
  const queued = resolved.next();
  assert.deepStrictEqual(await returned, { value: 'late', done: true });
  assert.deepStrictEqual(await queued, { value: undefined, done: true });
  assert.deepStrictEqual(order, ['finally']);

  const rejected = guarded();
  await rejected.next();
  assert.deepStrictEqual(await rejected.return(rejecting(new RangeError('return'))), { value: undefined, done: true });
  assert.deepStrictEqual(order, ['finally', 'RangeError', 'finally']);
}

{
  async function* returnsPromise() { return Promise.resolve('p'); }
  async function* returnsThenable() { return thenable('t'); }
  async function* catchesRejection() {
    try { return Promise.reject(new RangeError('r')); } catch (error) { return error.constructor.name; }
  }
  assert.deepStrictEqual(await returnsPromise().next(), { value: 'p', done: true });
  assert.deepStrictEqual(await returnsThenable().next(), { value: 't', done: true });
  assert.deepStrictEqual(await catchesRejection().next(), { value: 'RangeError', done: true });
}

{
  const results = (make, count = 3) => asyncIterable((() => { let i = 0; return () => { i++; return make(i, i > count); }; })());
  const plain = (value, done) => ({ value, done });

  assert.deepStrictEqual(await collect(results(plain)), [1, 2, 3]);
  Object.prototype.then = function (resolve) { delete Object.prototype.then; resolve({ value: 'hijacked', done: true }); };
  try { assert.deepStrictEqual(await collect(results(plain)), []); } finally { delete Object.prototype.then; }
  assert.deepStrictEqual(await collect(results(plain)), [1, 2, 3]);

  class Result { constructor(value, done) { this.value = value; this.done = done; } }
  const instance = (value, done) => new Result(value, done);
  assert.deepStrictEqual(await collect(results(instance)), [1, 2, 3]);
  Result.prototype.then = function (resolve) { resolve({ value: 'class', done: this.done }); };
  assert.deepStrictEqual(await collect(results(instance, 2)), ['class', 'class']);
  delete Result.prototype.then;
  assert.deepStrictEqual(await collect(results(instance)), [1, 2, 3]);

  const base = {};
  const derived = (value, done) => Object.assign(Object.create(base), { value, done });
  assert.deepStrictEqual(await collect(results(derived)), [1, 2, 3]);
  base.then = function (resolve) { resolve({ value: 'base', done: this.done }); };
  assert.deepStrictEqual(await collect(results(derived, 2)), ['base', 'base']);
  delete base.then;

  const ownThen = (value, done) => value === 2
    ? { value, done, then(resolve) { resolve({ value: 'own', done: false }); } }
    : { value, done };
  assert.deepStrictEqual(await collect(results(ownThen)), [1, 'own', 3]);
  assert.deepStrictEqual(await collect(results((value, done) => ({ value, done, then: 5 }))), [1, 2, 3]);

  const swapped = (value, done) => {
    const result = { value, done };
    if (value === 2) Object.setPrototypeOf(result, { then(resolve) { resolve({ value: 'swapped', done: false }); } });
    return result;
  };
  assert.deepStrictEqual(await collect(results(swapped)), [1, 'swapped', 3]);

  let calls = 0;
  const shared = { value: 1, done: false };
  const mutated = asyncIterable(() => {
    if (++calls === 3) shared.then = (resolve) => resolve({ value: 'late', done: true });
    return shared;
  });
  assert.deepStrictEqual(await collect(mutated), [1, 1]);

  const object = { a: 1 };
  assert.strictEqual(await object, object);
  Object.prototype.then = function (resolve) { delete Object.prototype.then; resolve('awaited'); };
  try { assert.strictEqual(await { a: 1 }, 'awaited'); } finally { delete Object.prototype.then; }
  assert.deepStrictEqual(await collect(new Set([{ a: 1 }, { a: 2, then(resolve) { resolve('t'); } }, { a: 3 }])), [{ a: 1 }, 't', { a: 3 }]);
}

if (typeof Symbol.asyncDispose === 'symbol') {
  const order = [];
  {
    await using resource = {
      [Symbol.asyncDispose]() {
        return { then(resolve) { setTimeout(() => { order.push('disposed'); resolve(); }, 1); } };
      },
    };
    void resource;
  }
  order.push('after');
  assert.deepStrictEqual(order, ['disposed', 'after']);

  await assert.rejects(async () => {
    await using resource = { [Symbol.asyncDispose]() { return rejecting(new RangeError('dispose')); } };
    void resource;
  }, RangeError);
}

{
  let n = 0;
  const stream = new ReadableStream({
    pull(controller) {
      return { then(resolve) { controller.enqueue(++n); if (n === 2) controller.close(); resolve(); } };
    },
  });
  assert.deepStrictEqual(await collect(stream), [1, 2]);
}

{
  let started = false;
  const stream = new ReadableStream({
    start() { return { then(resolve) { setTimeout(() => { started = true; resolve(); }, 1); } }; },
    pull(controller) { assert.ok(started); controller.enqueue('x'); controller.close(); },
  });
  assert.deepStrictEqual(await collect(stream), ['x']);
}

{
  assert.strictEqual(ReadableStream.from.length, 1);
  assert.ok(ReadableStream.from([]) instanceof ReadableStream);
  assert.deepStrictEqual(await collect(ReadableStream.from([1, Promise.resolve(2), thenable(3)])), [1, 2, 3]);
  assert.deepStrictEqual(await collect(ReadableStream.from('ab')), ['a', 'b']);
  assert.deepStrictEqual(await collect(ReadableStream.from((async function* () { yield 'x'; yield 'y'; })())), ['x', 'y']);

  let n = 0;
  assert.deepStrictEqual(await collect(ReadableStream.from(asyncIterable(() => thenable({ value: ++n, done: n > 2 })))), [1, 2]);

  assert.throws(() => ReadableStream.from({}), TypeError);
  assert.throws(() => ReadableStream.from(null), TypeError);
  assert.throws(() => ReadableStream.from(5), TypeError);
  await assert.rejects(collect(ReadableStream.from(asyncIterable(() => { throw new RangeError('next'); }))), RangeError);
  await assert.rejects(collect(ReadableStream.from(asyncIterable(() => 4))), TypeError);

  let pulled = 0;
  const lazy = ReadableStream.from(asyncIterable(() => ({ value: ++pulled, done: false })));
  await new Promise((resolve) => setTimeout(resolve, 2));
  assert.strictEqual(pulled, 0);

  const seen = [];
  const reader = ReadableStream.from(asyncIterable(() => ({ value: 1, done: false }), { return(reason) { seen.push(reason); return {}; } })).getReader();
  assert.strictEqual((await reader.read()).value, 1);
  await reader.cancel('why');
  assert.deepStrictEqual(seen, ['why']);

  await assert.rejects(ReadableStream.from(asyncIterable(() => ({ value: 1, done: false }), { return: () => 3 })).cancel(), TypeError);
  assert.strictEqual(await ReadableStream.from(asyncIterable(() => ({ value: 1, done: false }))).cancel(), undefined);
}

assert.deepStrictEqual(await Array.fromAsync(asyncIterable((() => { let n = 0; return () => thenable({ value: ++n, done: n > 2 }); })())), [1, 2]);

{
  async function shortened() {
    arguments.length = 1;
    return collect(arguments);
  }
  assert.deepStrictEqual(await shortened(1, 2, 3), [1]);

  const holey = [1, , 3];
  assert.deepStrictEqual(await collect(holey), [1, undefined, 3]);

  const growing = [1, 2];
  const seen = [];
  for await (const value of growing) {
    seen.push(value);
    if (seen.length < 3) growing.push(value * 10);
  }
  assert.deepStrictEqual(seen, [1, 2, 10, 20]);

  let closed = 0;
  const endless = asyncIterable(() => ({ value: 1, done: false }), { return() { closed++; return {}; } });
  for await (const value of endless) { assert.strictEqual(value, 1); break; }
  for await (const value of endless) { void value; break; }
  assert.strictEqual(closed, 2);
}

console.log('ok');
