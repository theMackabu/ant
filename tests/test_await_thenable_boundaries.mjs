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

{
  const installs = (make) => {
    let calls = 0;
    for (let round = 0; round < 3000; round++) {
      const iterator = make()[Symbol.iterator]();
      for (const value of iterator) { void value; iterator.return = () => { calls++; return {}; }; break; }
    }
    return calls;
  };
  assert.strictEqual(installs(() => new Set([1, 2])), 3000);
  assert.strictEqual(installs(() => new Map([[1, 2]])), 3000);

  let swapped = 0;
  for (let round = 0; round < 3000; round++) {
    const iterator = new Set([1, 2])[Symbol.iterator]();
    for (const value of iterator) {
      void value;
      Object.setPrototypeOf(iterator, { next: () => ({ done: true }), return() { swapped++; return {}; } });
      break;
    }
  }
  assert.strictEqual(swapped, 3000);
}

{
  const tagged = Promise.resolve(7);
  let reads = 0;
  Object.defineProperty(tagged, 'constructor', { get() { if (reads++) throw new RangeError('second read'); return Promise; } });
  assert.deepStrictEqual(await collect([tagged]), [7]);
  assert.strictEqual(reads, 1);
}

{
  const shared = { done: false, value: 1 };
  let calls = 0;
  const mutating = asyncIterable(() => {
    if (calls++) return { done: true };
    queueMicrotask(() => { shared.value = 2; });
    return shared;
  });
  assert.deepStrictEqual(await collect(mutating), [2]);

  let valueReads = 0;
  await collect(asyncIterable(() => ({ done: true, get value() { valueReads++; return 1; } })));
  assert.strictEqual(valueReads, 0);
}

{
  await null;
  Object.prototype.then = function (resolve) { delete Object.prototype.then; resolve({ done: true }); };
  try { assert.deepStrictEqual(await collect([1, 2]), []); } finally { delete Object.prototype.then; }

  await null;
  Object.prototype.then = function (resolve) { delete Object.prototype.then; resolve(5); };
  try { await assert.rejects(collect([1]), TypeError); } finally { delete Object.prototype.then; }
}

if (typeof Symbol.asyncDispose === 'symbol') {
  const order = [];
  {
    await using first = { [Symbol.dispose]() { order.push('first'); } };
    await using second = { [Symbol.dispose]() { order.push('second'); queueMicrotask(() => order.push('microtask')); } };
    void first; void second;
  }
  assert.deepStrictEqual(order, ['second', 'microtask', 'first']);

  const mixed = [];
  {
    await using outer = { [Symbol.asyncDispose]() { mixed.push('async'); } };
    using inner = { [Symbol.dispose]() { mixed.push('sync'); queueMicrotask(() => mixed.push('microtask')); } };
    void outer; void inner;
  }
  assert.deepStrictEqual(mixed, ['sync', 'async', 'microtask']);

  if (typeof AsyncDisposableStack === 'function') {
    const stacked = [];
    const stack = new AsyncDisposableStack();
    stack.use({ [Symbol.dispose]() { stacked.push('first'); } });
    stack.use({ [Symbol.dispose]() { stacked.push('second'); queueMicrotask(() => stacked.push('microtask')); } });
    await stack.disposeAsync();
    assert.deepStrictEqual(stacked, ['second', 'microtask', 'first']);
  }
}

{
  const resolves = (value) => function (resolve) { resolve(value); };
  const settle = async (make, mutate) => {
    for (let round = 0; round < 50; round++) { await make(); await Promise.resolve(make()); }
    const object = make();
    mutate(object);
    return [await object, await Promise.resolve(object)].map((value) => value === object ? 'object' : value);
  };

  assert.deepStrictEqual(await settle(() => ({ a: 1 }), (o) => { o.then = resolves('assigned'); }), ['assigned', 'assigned']);
  assert.deepStrictEqual(await settle(() => ({ a: 1 }), (o) => Object.defineProperty(o, 'then', { get: () => resolves('getter') })), ['getter', 'getter']);
  assert.deepStrictEqual(await settle(() => ({ a: 1 }), (o) => { o.then = 1; delete o.then; o.then = resolves('readded'); }), ['readded', 'readded']);
  assert.deepStrictEqual(await settle(() => ({ a: 1 }), (o) => Object.setPrototypeOf(o, { then: resolves('proto') })), ['proto', 'proto']);

  const many = () => { const o = {}; for (let i = 0; i < 200; i++) o['k' + i] = i; return o; };
  assert.deepStrictEqual(await settle(many, (o) => { for (let i = 0; i < 150; i++) delete o['k' + i]; o.then = resolves('dictionary'); }), ['dictionary', 'dictionary']);

  class Later { constructor() { this.a = 1; } }
  for (let round = 0; round < 50; round++) await new Later();
  Later.prototype.then = resolves('class');
  assert.strictEqual(await new Later(), 'class');
  delete Later.prototype.then;

  let chain = { then: resolves('deep') };
  for (let i = 0; i < 20; i++) chain = Object.create(chain);
  assert.strictEqual(await chain, 'deep');

  const bare = Object.create(null);
  assert.strictEqual(await bare, bare);
  const literal = { [Symbol('then')]: 1 };
  assert.strictEqual(await literal, literal);
}

{
  const within = (promise) => Promise.race([promise, new Promise((resolve) => setTimeout(() => resolve('hung'), 100))]);
  let returns = 0;
  const hanging = { [Symbol.iterator]() { return {
    next: () => ({ done: false, value: Promise.reject(new RangeError('original')) }),
    return() { returns++; return { done: true, value: new Promise(() => {}) }; },
  }; } };
  const outcome = await within((async () => { try { for await (const value of hanging) void value; return 'completed'; } catch (error) { return error.message; } })());
  assert.strictEqual(outcome, 'original');
  assert.strictEqual(returns, 1);

  const order = [];
  Promise.resolve().then(() => order.push('t1')).then(() => order.push('t2')).then(() => order.push('t3'));
  const rejecting = { [Symbol.iterator]() { return {
    next: () => ({ done: false, value: Promise.reject(new RangeError('value')) }),
    return() { order.push('return'); return {}; },
  }; } };
  try { for await (const value of rejecting) void value; } catch { order.push('caught'); }
  assert.deepStrictEqual(order.slice(0, 4), ['t1', 'return', 't2', 'caught']);
}

{
  const prototype = Object.create(Promise.prototype);
  let reads = 0;
  Object.defineProperty(prototype, 'constructor', { get() { if (reads++) throw new RangeError('second read'); return Promise; } });
  const inherited = Promise.resolve(9);
  Object.setPrototypeOf(inherited, prototype);
  assert.deepStrictEqual(await collect([inherited]), [9]);
  assert.strictEqual(reads, 1);
}

if (typeof Symbol.asyncDispose === 'symbol') {
  const order = [];
  try {
    await using first = { [Symbol.dispose]() { order.push('first'); } };
    await using second = { [Symbol.dispose]() { order.push('second'); queueMicrotask(() => order.push('microtask')); throw new RangeError('dispose'); } };
    void first; void second;
  } catch (error) { order.push(error.constructor.name); }
  assert.deepStrictEqual(order, ['second', 'microtask', 'first', 'RangeError']);

  const species = Object.getOwnPropertyDescriptor(Promise, Symbol.species);
  Object.defineProperty(Promise, Symbol.species, { configurable: true, get() { throw new RangeError('species'); } });
  try {
    { await using resource = { [Symbol.asyncDispose]() { return Promise.resolve(); } }; void resource; }
    if (typeof AsyncDisposableStack === 'function') {
      const stack = new AsyncDisposableStack();
      stack.use({ [Symbol.asyncDispose]() { return Promise.resolve(); } });
      await stack.disposeAsync();
    }
  } finally {
    Object.defineProperty(Promise, Symbol.species, species);
  }
}

{
  const reparent = (prototype, run) => {
    let calls = 0;
    const parent = Object.getPrototypeOf(prototype);
    Object.setPrototypeOf(prototype, Object.create(parent, { return: { value() { calls++; return {}; }, configurable: true } }));
    try { run(); } finally { Object.setPrototypeOf(prototype, parent); }
    return calls;
  };
  const setIterator = Object.getPrototypeOf(new Set()[Symbol.iterator]());
  const mapIterator = Object.getPrototypeOf(new Map()[Symbol.iterator]());
  const arrayIterator = Object.getPrototypeOf([][Symbol.iterator]());
  assert.strictEqual(reparent(setIterator, () => { for (const value of new Set([1])) { void value; break; } }), 1);
  assert.strictEqual(reparent(mapIterator, () => { for (const value of new Map([[1, 1]])) { void value; break; } }), 1);
  assert.strictEqual(reparent(arrayIterator, () => { for (const value of [1]) { void value; break; } }), 1);
}

{
  await null;
  Math.max.then = (resolve) => resolve(7);
  try { assert.deepStrictEqual(await collect([Math.max]), [7]); } finally { delete Math.max.then; }
}

{
  const timing = async (make) => {
    const order = [];
    let chain = Promise.resolve();
    for (let i = 1; i <= 6; i++) chain = chain.then(() => order.push('t' + i));
    await make(order);
    await new Promise((resolve) => setTimeout(resolve, 1));
    return order.join(' ');
  };
  async function* once() { yield 1; }
  async function* guarded(order) { try { yield 1; } finally { order.push('finally'); } }

  assert.strictEqual(await timing(async (order) => { order.push('r' + (await once().return(5)).value); }), 't1 t2 r5 t3 t4 t5 t6');
  assert.strictEqual(await timing(async (order) => {
    const it = guarded(order);
    await it.next();
    order.push('r' + (await it.return(5)).value);
  }), 't1 t2 t3 finally t4 r5 t5 t6');
  assert.strictEqual(await timing(async (order) => {
    for await (const value of (async function* () { yield 1; yield 2; })()) { void value; order.push('body'); break; }
    order.push('after');
  }), 't1 t2 body t3 t4 after t5 t6');
}

function promiseWithThrowingConstructor(error) {
  const promise = Promise.resolve();
  Object.defineProperty(promise, 'constructor', { get() { throw error; } });
  return promise;
}

{
  const failure = new Error('constructor');
  const calls = [];
  const iterator = {
    [Symbol.iterator]() { return this; },
    next() { return { value: promiseWithThrowingConstructor(failure), done: false }; },
    return() {
      calls.push('return');
      return { get value() { calls.push('value'); } };
    },
  };
  await assert.rejects(collect(iterator), error => error === failure);
  assert.deepStrictEqual(calls, ['return']);
}

{
  const failure = new Error('next');
  const throwingNext = () => { throw failure; };
  async function checkOrder(iterable, expected, expectedError) {
    const order = [];
    const loop = (async () => {
      try {
        for await (const value of iterable) assert.fail('unexpected loop body');
      } catch (error) {
        assert.ok(expectedError(error));
        order.push('catch');
      }
    })();
    order.push('caller');
    await loop;
    assert.deepStrictEqual(order, expected);
  }
  const sync = next => ({ [Symbol.iterator]() { return { next }; } });
  await checkOrder(sync(throwingNext), ['caller', 'catch'], error => error === failure);
  await checkOrder(asyncIterable(throwingNext), ['catch', 'caller'], error => error === failure);
  for (const iterable of [sync(() => 5), asyncIterable(() => 5)])
    await checkOrder(iterable, ['caller', 'catch'], error => error instanceof TypeError);
}

if (typeof AsyncDisposableStack === 'function') {
  const first = new Error('first');
  const second = new Error('second');
  const resource = error => ({ [Symbol.asyncDispose]() { return promiseWithThrowingConstructor(error); } });
  const suppressed = error => error instanceof SuppressedError && error.error === first && error.suppressed === second;

  await assert.rejects(async () => {
    await using a = resource(first);
    await using b = resource(second);
  }, suppressed);

  const stack = new AsyncDisposableStack();
  stack.use(resource(first));
  stack.use(resource(second));
  await assert.rejects(stack.disposeAsync(), suppressed);
}

{
  const failure = new Error('reading wrapped result');
  for (const wrapped of [5, { get done() { throw failure; } }, { get value() { throw failure; } }]) {
    let closed = 0;
    const iterable = {
      [Symbol.iterator]() { return this; },
      next() {
        Object.prototype.then = resolve => {
          delete Object.prototype.then;
          resolve(wrapped);
        };
        return { value: 1, done: false };
      },
      return() { closed++; return {}; },
    };
    try {
      await assert.rejects(collect(iterable), error => wrapped === 5 ? error instanceof TypeError : error === failure);
      assert.strictEqual(closed, 0);
    } finally { delete Object.prototype.then; }
  }
}

{
  const vm = await import('node:vm');
  const context = vm.createContext({ record: [] }, { microtaskMode: 'afterEvaluate' });
  vm.runInContext('(async function* () { yield 1; })().return(1).then((r) => record.push("return", r.value));', context);
  vm.runInContext('(async function* () { yield 7; })().next().then((r) => record.push("yield", r.value));', context);
  assert.deepStrictEqual(Array.from(context.record), ['return', 1, 'yield', 7]);
}

{
  const readOnce = (value) => {
    const promise = Promise.resolve(value);
    let reads = 0;
    Object.defineProperty(promise, 'constructor', { get() { if (reads++) throw new RangeError('second read'); return Promise; } });
    return promise;
  };
  async function* once() { yield 1; }
  async function* empty() {}

  assert.deepStrictEqual(await once().return(readOnce(7)), { value: 7, done: true });
  const suspended = once();
  await suspended.next();
  assert.deepStrictEqual(await suspended.return(readOnce(7)), { value: 7, done: true });
  const finished = empty();
  await finished.next();
  assert.deepStrictEqual(await finished.return(readOnce(7)), { value: 7, done: true });
}

if (typeof Symbol.asyncDispose === 'symbol') {
  const order = [];
  {
    await using first = { [Symbol.asyncDispose]() { order.push('first'); } };
    await using second = { [Symbol.asyncDispose]() { order.push('second'); queueMicrotask(() => order.push('tick')); return 3; } };
    void first; void second;
  }
  assert.deepStrictEqual(order, ['second', 'tick', 'first']);

  if (typeof AsyncDisposableStack === 'function') {
    const deferred = [];
    const stack = new AsyncDisposableStack();
    stack.defer(() => { deferred.push('first'); });
    stack.defer(() => { deferred.push('second'); queueMicrotask(() => deferred.push('tick')); return 3; });
    await stack.disposeAsync();
    assert.deepStrictEqual(deferred, ['second', 'tick', 'first']);
  }

  const timing = async (body) => {
    const seen = [];
    let chain = Promise.resolve();
    for (let i = 1; i <= 6; i++) chain = chain.then(() => seen.push('t' + i));
    await body(seen);
    seen.push('after');
    await new Promise((resolve) => setTimeout(resolve, 1));
    return seen.join(' ');
  };
  assert.strictEqual(await timing(async (seen) => { await using resource = { [Symbol.asyncDispose]() { seen.push('d'); return 1; } }; void resource; }), 'd t1 t2 after t3 t4 t5 t6');
  assert.strictEqual(await timing(async (seen) => { await using resource = { [Symbol.asyncDispose]() { seen.push('d'); return Promise.resolve(); } }; void resource; }), 'd t1 t2 after t3 t4 t5 t6');
  assert.strictEqual(await timing(async (seen) => {
    await using first = { [Symbol.asyncDispose]() { seen.push('d1'); } };
    await using second = { [Symbol.asyncDispose]() { seen.push('d2'); } };
    void first; void second;
  }), 'd2 t1 d1 t2 t3 after t4 t5 t6');
}

if (typeof Symbol.asyncDispose === 'symbol') {
  const failure = new RangeError('dispose');
  const throwing = { [Symbol.asyncDispose]() { throw failure; } };
  const order = [];
  const scope = (async () => {
    try { await using resource = throwing; }
    catch (error) { assert.strictEqual(error, failure); order.push('catch'); }
  })();
  order.push('caller');
  await scope;
  assert.deepStrictEqual(order, ['catch', 'caller']);

  const withNull = [];
  const pending = (async () => {
    try { await using empty = null; await using resource = throwing; }
    catch (error) { assert.strictEqual(error, failure); withNull.push('catch'); }
  })();
  withNull.push('caller');
  await pending;
  assert.deepStrictEqual(withNull, ['caller', 'catch']);

  const checkpoints = [];
  const mixed = (async () => {
    using first = { [Symbol.dispose]() { checkpoints.push('first'); } };
    await using empty = null;
    using second = { [Symbol.dispose]() { checkpoints.push('second'); } };
    await using last = undefined;
  })();
  checkpoints.push('caller');
  queueMicrotask(() => checkpoints.push('tick'));
  await mixed;
  assert.deepStrictEqual(checkpoints, ['caller', 'second', 'tick', 'first']);

  const ignored = Promise.reject(failure);
  ignored.catch(() => {});
  for (const value of [ignored, new Promise(() => {})]) {
    const seen = [];
    const cleanup = (async () => {
      await using outer = { [Symbol.asyncDispose]() { seen.push('outer'); } };
      using inner = { [Symbol.dispose]() { seen.push('inner'); return value; } };
    })();
    assert.deepStrictEqual(seen, ['inner', 'outer']);
    await cleanup;
  }
}

if (typeof AsyncDisposableStack === 'function') {
  for (const value of [null, undefined]) {
    const stack = new AsyncDisposableStack();
    stack.use(value);
    const seen = [];
    const done = stack.disposeAsync().then(() => seen.push('done'));
    queueMicrotask(() => seen.push('tick'));
    await done;
    assert.deepStrictEqual(seen, ['tick', 'done']);
  }

  for (const [dispose, expected] of [
    [() => 3, 'done'],
    [() => Promise.resolve(), 'done'],
    [() => Promise.reject('failure'), 'rejected'],
  ]) {
    const stack = new AsyncDisposableStack();
    stack.defer(dispose);
    const seen = [];
    const done = stack.disposeAsync().then(() => seen.push('done'), () => seen.push('rejected'));
    queueMicrotask(() => seen.push('tick'));
    await done;
    assert.deepStrictEqual(seen, ['tick', expected]);
  }
}

for (const stop of [true, false]) {
  const seen = [];
  let calls = 0;
  const source = {
    [Symbol.iterator]() { return this; },
    next() { return { done: ++calls !== 2, value: calls }; },
    return() { seen.push('close'); return { done: true }; },
  };
  Object.defineProperty(Object.prototype, 'then', {
    configurable: true,
    get() {
      if (this.done !== true || this.value !== 1) return undefined;
      delete Object.prototype.then;
      return resolve => resolve({ done: false, value: 'changed' });
    },
  });
  try {
    for await (const value of source) {
      seen.push(value);
      if (stop) break;
    }
  } finally { delete Object.prototype.then; }
  assert.deepStrictEqual(seen, stop ? ['changed', 'close'] : ['changed', 2]);
  assert.strictEqual(calls, stop ? 1 : 3);
}

for (const stop of [false, true]) {
  const values = [];
  const proto = Object.getPrototypeOf(values.values());
  const savedReturn = Object.getOwnPropertyDescriptor(proto, 'return');
  const seen = [];
  if (stop) Object.defineProperty(proto, 'return', { configurable: true, value() {
    seen.push(this.next().done);
    return { done: true };
  } });
  Object.defineProperty(Object.prototype, 'then', {
    configurable: true,
    get() {
      if (this.done !== true) return undefined;
      delete Object.prototype.then;
      values.push('added after exhaustion');
      return resolve => resolve({ done: false, value: 'last' });
    },
  });
  try {
    for await (const value of values) {
      seen.push(value);
      if (stop) break;
    }
  } finally {
    delete Object.prototype.then;
    if (stop && savedReturn) Object.defineProperty(proto, 'return', savedReturn);
    else if (stop) delete proto.return;
  }
  assert.deepStrictEqual(seen, stop ? ['last', true] : ['last']);
}

{
  const bodyError = new Error('body'), disposeError = new Error('dispose');
  const loops = [
    async (source, body) => { for (await using x of source) { body(); break; } },
    async (source, body) => { for await (await using x of source) { body(); break; } },
  ];
  for (const loop of loops) for (const failure of ['body', 'disposer', 'both']) {
    const order = [];
    const resource = { [Symbol.asyncDispose]() {
      order.push('dispose');
      if (failure !== 'body') return Promise.reject(disposeError);
    } };
    const source = {
      [Symbol.iterator]() { return this; },
      next() { return { value: resource, done: false }; },
      return() { order.push('close'); throw new Error('close'); },
    };
    await assert.rejects(loop(source, () => { if (failure !== 'disposer') throw bodyError; }), e => {
      if (failure === 'both') return e instanceof SuppressedError && e.error === disposeError && e.suppressed === bodyError;
      return e === (failure === 'body' ? bodyError : disposeError);
    });
    assert.deepStrictEqual(order, ['dispose', 'close']);
  }
}

{
  async function leave(order, skip) {
    exit: {
      using x = { [Symbol.dispose]() { order.push('disposed'); } };
      if (skip) break exit;
      await using empty = null;
    }
    order.push('left');
  }
  for (const skip of [true, false]) {
    const order = [];
    const work = leave(order, skip);
    order.push('caller');
    await work;
    assert.deepStrictEqual(order, skip ? ['disposed', 'left', 'caller'] : ['caller', 'disposed', 'left']);
  }
}

{
  const error = new Error('constructor');
  const p = Promise.resolve();
  Object.defineProperty(p, 'constructor', { get() { throw error; } });
  const resource = { [Symbol.asyncDispose]() { return p; } };
  for (const nullFirst of [true, false]) {
    const seen = [];
    const work = (async () => {
      try {
        await using a = nullFirst ? null : resource;
        await using b = nullFirst ? resource : null;
      } catch (e) { seen.push(e); }
    })();
    seen.push('caller');
    await work;
    assert.deepStrictEqual(seen, [error, 'caller']);
  }
}

{
  const error = new Error('before registration');
  async function leave(order, mode) {
    try {
      scope: {
        if (mode === 'throw') throw error;
        if (mode === 'break') break scope;
        await using empty = null;
      }
      order.push('left');
    } catch (e) { order.push(e); }
  }
  for (const [mode, expected] of [
    ['break', ['left', 'caller']], ['throw', [error, 'caller']], ['register', ['caller', 'left']],
  ]) {
    const order = [];
    const work = leave(order, mode);
    order.push('caller');
    await work;
    assert.deepStrictEqual(order, expected);
  }
}

{
  const order = [];
  const disposable = name => ({ [Symbol.asyncDispose]: async () => { await 0; order.push(name); } });
  const source = {
    [Symbol.asyncIterator]() { return this; },
    next() { return { value: disposable('iteration'), done: false }; },
    async return() { await 0; order.push('close'); return { done: true }; },
  };
  async function* generate() {
    await using outer = disposable('outer');
    for await (await using item of source) {
      await using inner = disposable('inner');
      try { yield 1; } finally { order.push('finally'); }
    }
  }
  const it = generate();
  assert.deepStrictEqual(await it.next(), { value: 1, done: false });
  assert.deepStrictEqual(await it.return(7), { value: 7, done: true });
  assert.deepStrictEqual(order, ['finally', 'inner', 'iteration', 'close', 'outer']);
}

{
  const order = [];
  const failure = new Error('dispose');
  const outerFailure = new Error('outer dispose');
  const source = {
    [Symbol.iterator]() { return this; },
    next() { return { value: { [Symbol.asyncDispose]() { throw failure; } }, done: false }; },
    return() { order.push('close'); throw new Error('close'); },
  };
  async function* generate() {
    await using last = { async [Symbol.asyncDispose]() { await 0; order.push('last'); } };
    await using outer = { async [Symbol.asyncDispose]() { throw outerFailure; } };
    for (await using item of source) yield* [1, 2];
  }
  const it = generate();
  await it.next();
  await assert.rejects(it.return(7), e =>
    e instanceof SuppressedError && e.error === outerFailure && e.suppressed === failure);
  assert.deepStrictEqual(order, ['close', 'last']);
}

{
  const order = [];
  function* generate() {
    using outer = { [Symbol.dispose]() { order.push('outer'); } };
    for (const value of [1, 2]) {
      using inner = { [Symbol.dispose]() { order.push(value); } };
      yield value;
    }
  }
  const it = generate();
  it.next();
  assert.deepStrictEqual(it.return(7), { value: 7, done: true });
  assert.deepStrictEqual(order, [1, 'outer']);
}

console.log('ok');
