import assert from 'node:assert';

const thenable = (value) => ({ then(resolve) { resolve(value); } });
const rejecting = (error) => ({ then(_, reject) { reject(error); } });
const asyncIterable = (next, extra = {}) => ({ [Symbol.asyncIterator]() { return { next, ...extra }; } });

{
  const vm = await import('node:vm');
  const context = vm.createContext({});
  const make = vm.runInContext('(() => ({ a: 1 }))', context);
  const foreign = make();
  await vm.runInContext('(async (o) => { await o; await o; })', context)(make());
  await Promise.resolve(make());
  vm.runInContext('Object.prototype.then = function (resolve) { delete Object.prototype.then; resolve(42); }', context);
  assert.strictEqual(await Promise.resolve(foreign), 42);
}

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

{
  const order = [];
  const pending = (async () => { for await (const value of [{}]) { void value; order.push('body'); } })();
  order.push('caller');
  await pending;
  assert.deepStrictEqual(order, ['caller', 'body']);
}

{
  const finalRejection = { [Symbol.iterator]() { return { next: () => ({ done: true, value: Promise.reject(new RangeError('final')) }) }; } };
  await assert.rejects(collect(finalRejection), RangeError);

  let step = 0;
  const finalThenable = { [Symbol.iterator]() { return { next: () => step++ ? { done: true, value: thenable('end') } : { done: false, value: 1 } }; } };
  assert.deepStrictEqual(await collect(finalThenable), [1]);

  const leave = async (iterable) => { for await (const value of iterable) { void value; break; } };
  const closing = (result) => ({ [Symbol.iterator]() { return { next: () => ({ done: false, value: 1 }), return: () => result }; } });
  await assert.rejects(leave(closing({ done: true, value: Promise.reject(new RangeError('cleanup')) })), RangeError);
  await assert.rejects(leave(closing(5)), TypeError);
  await leave(closing({ done: true, value: thenable(3) }));
}

if (typeof Symbol.asyncDispose === 'symbol') {
  {
    await using resource = { [Symbol.dispose]() { return rejecting(new RangeError('ignored')); } };
    void resource;
  }
  const handled = Promise.reject(new RangeError('ignored'));
  handled.catch(() => {});
  {
    await using resource = { [Symbol.dispose]() { return handled; } };
    void resource;
  }
}

{
  const finished = new Set([1, 2])[Symbol.iterator]();
  finished.next = () => ({ done: true, value: undefined });
  assert.deepStrictEqual(await collect(finished), []);
  assert.deepStrictEqual([...finished], []);

  const entries = new Map([[1, 2]])[Symbol.iterator]();
  entries.next = () => ({ done: true, value: undefined });
  assert.deepStrictEqual(await collect(entries), []);

  const closed = [];
  const asyncClosed = new Set([1, 2])[Symbol.iterator]();
  asyncClosed.return = () => { closed.push('async'); return {}; };
  for await (const value of asyncClosed) { void value; break; }
  const syncClosed = new Set([1, 2])[Symbol.iterator]();
  syncClosed.return = () => { closed.push('sync'); return {}; };
  for (const value of syncClosed) { void value; break; }
  assert.deepStrictEqual(closed, ['async', 'sync']);
}

{
  async function* two() { yield 1; yield 2; }
  const generator = two();
  await generator.next();
  let reentered;
  const result = await generator.return({ get then() { reentered = generator.next(); return undefined; } });
  assert.strictEqual(result.done, true);
  assert.deepStrictEqual(await reentered, { value: undefined, done: true });

  class Tagged extends Promise {
    then(onFulfilled, onRejected) { return super.then((value) => onFulfilled('tagged:' + value), onRejected); }
  }
  const tagged = two();
  await tagged.next();
  assert.deepStrictEqual(await tagged.return(Tagged.resolve('x')), { value: 'tagged:x', done: true });
}

{
  let returns = 0;
  const delegate = (onReturn) => ({ [Symbol.iterator]() { return { next: () => ({ done: false, value: 1 }), return: onReturn }; } });

  async function* notDone() { yield* delegate(() => { returns++; return { done: false, value: rejecting(new RangeError('return')) }; }); }
  const first = notDone();
  await first.next();
  await assert.rejects(first.return(0), RangeError);
  assert.strictEqual(returns, 1);

  async function* doneThenable() { yield* delegate(() => ({ done: true, value: thenable('returned') })); }
  const second = doneThenable();
  await second.next();
  assert.deepStrictEqual(await second.return(0), { value: 'returned', done: true });

  function* finishing() { yield 1; return thenable('finished'); }
  let completion;
  async function* outer() { completion = yield* finishing(); }
  assert.deepStrictEqual(await collect(outer()), [1]);
  assert.strictEqual(completion, 'finished');

  let closes = 0;
  const failing = { [Symbol.iterator]() { return { next: () => ({ done: false, value: rejecting(new RangeError('next')) }), return() { closes++; return {}; } }; } };
  async function* failingOuter() { yield* failing; }
  await assert.rejects(failingOuter().next(), RangeError);
  assert.strictEqual(closes, 1);
}

{
  let reads = 0;
  const result = { value: 'chunk', done: false, get then() { if (reads++) throw new RangeError('second read'); return undefined; } };
  const stream = ReadableStream.from(asyncIterable(() => result));
  assert.strictEqual((await stream.getReader().read()).value, 'chunk');
  assert.strictEqual(reads, 1);
}

{
  const order = async (iterable) => {
    const seen = [];
    const pending = (async () => { for await (const value of iterable) { void value; seen.push('body'); } seen.push('end'); })();
    seen.push('caller');
    await pending;
    return seen;
  };
  let calls = 0;
  const plainResults = asyncIterable(() => ({ value: 1, done: calls++ > 0 }));

  assert.deepStrictEqual(await order([1]), ['caller', 'body', 'end']);
  assert.deepStrictEqual(await order([]), ['caller', 'end']);
  assert.deepStrictEqual(await order(new Set([1])), ['caller', 'body', 'end']);
  assert.deepStrictEqual(await order('a'), ['caller', 'body', 'end']);
  assert.deepStrictEqual(await order((function* () { yield 1; })()), ['caller', 'body', 'end']);
  assert.deepStrictEqual(await order(plainResults), ['caller', 'body', 'end']);
  assert.deepStrictEqual(await order(asyncIterable(() => ({ done: true }))), ['caller', 'end']);

  const settled = Promise.resolve(5);
  let steps = 0;
  for await (const value of asyncIterable(() => ({ value: settled, done: steps++ > 0 }))) assert.strictEqual(value, settled);
}

if (typeof AsyncDisposableStack === 'function') {
  const stack = new AsyncDisposableStack();
  let receiver;
  const resource = { [Symbol.dispose]() { receiver = this; return rejecting(new RangeError('ignored')); } };
  stack.use(resource);
  await stack.disposeAsync();
  assert.strictEqual(receiver, resource);

  const failing = new AsyncDisposableStack();
  failing.use({ [Symbol.asyncDispose]() { return rejecting(new RangeError('seen')); } });
  await assert.rejects(failing.disposeAsync(), RangeError);
}

{
  async function* guarded() { try { yield 1; yield 2; } catch (error) { yield 'caught ' + error.message; } }
  const generator = guarded();
  await generator.next();
  const settled = Promise.resolve('value');
  let queued;
  Object.defineProperty(settled, 'constructor', { get() { queued = generator.next(); throw new Error('constructor'); } });
  assert.deepStrictEqual(await generator.return(settled), { value: 'caught constructor', done: false });
  assert.deepStrictEqual(await queued, { value: undefined, done: true });
}

{
  const leave = async (result) => {
    const iterable = { [Symbol.iterator]() { return { next: () => ({ done: false, value: 1 }), return: () => result }; } };
    for await (const value of iterable) { void value; break; }
  };
  await assert.rejects(leave({ get done() { throw new RangeError('done'); }, value: 1 }), RangeError);
  await leave({ done: true, value: 1, get then() { throw new RangeError('then'); } });

  const reads = [];
  await leave({
    get done() { reads.push('done'); return true; },
    get value() { reads.push('value'); return 1; },
    get then() { reads.push('then'); return undefined; },
  });
  assert.deepStrictEqual(reads, ['done', 'value']);
}

if (typeof Symbol.asyncDispose === 'symbol') {
  {
    await using outer = { [Symbol.asyncDispose]() {} };
    using inner = { [Symbol.dispose]() { return rejecting(new RangeError('ignored')); } };
    void outer; void inner;
  }
}

{
  let calls = 0;
  const cleanup = () => { calls++; return {}; };

  const syncIterator = new Set([1, 2])[Symbol.iterator]();
  for (const value of syncIterator) { void value; syncIterator.return = cleanup; break; }
  const asyncIterator = new Set([1, 2])[Symbol.iterator]();
  for await (const value of asyncIterator) { void value; asyncIterator.return = cleanup; break; }
  assert.strictEqual(calls, 2);

  const tagged = new Set([1, 2])[Symbol.iterator]();
  tagged.tag = 'x';
  assert.deepStrictEqual([...tagged], [1, 2]);

  const replaced = new Set([1, 2, 3])[Symbol.iterator]();
  const seen = [];
  for (const value of replaced) { seen.push(value); replaced.next = () => ({ done: true }); }
  assert.deepStrictEqual(seen, [1, 2, 3]);
}

{
  const interleave = async (make) => {
    const order = [];
    const first = (async () => { for await (const value of make()) { void value; order.push('a'); } })();
    const second = (async () => { for await (const value of make()) { void value; order.push('b'); } })();
    await first;
    await second;
    return order.join('');
  };
  assert.strictEqual(await interleave(() => [1, 2, 3]), 'ababab');
  assert.strictEqual(await interleave(() => new Set([1, 2, 3])), 'ababab');
  assert.strictEqual(await interleave(() => asyncIterable((() => { let i = 0; return () => ({ value: i, done: ++i > 3 }); })())), 'ababab');

  const chained = [];
  const loop = (async () => { for await (const value of [1, 2, 3]) chained.push('a' + value); })();
  Promise.resolve().then(() => chained.push('t1')).then(() => chained.push('t2')).then(() => chained.push('t3'));
  await loop;
  assert.deepStrictEqual(chained, ['t1', 'a1', 't2', 't3', 'a2', 'a3']);

  const steps = [];
  async function* generator() { for await (const value of [1, 2]) { steps.push('loop' + value); yield value; } }
  const it = generator();
  const pending = it.next();
  steps.push('next');
  await pending;
  const second = it.next();
  steps.push('next');
  await second;
  assert.deepStrictEqual(steps, ['next', 'loop1', 'next', 'loop2']);
}

console.log('ok');
