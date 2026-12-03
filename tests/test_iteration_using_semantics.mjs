import assert from 'node:assert';

const closing = (log, options = {}) => ({
  [Symbol.iterator]() {
    return {
      next: () => ({ value: undefined, done: false }),
      return() {
        log.push('return');
        if (options.throws) throw new RangeError('close');
        return {};
      },
    };
  },
});

{
  const log = [];
  function* declared() { let [x = yield 1] = closing(log); void x; }
  const it = declared();
  it.next();
  assert.deepStrictEqual(it.return(5), { value: 5, done: true });
  assert.deepStrictEqual(log, ['return']);
}

{
  const log = [];
  function* declared() { let [x = yield 1] = closing(log, { throws: true }); void x; }
  const it = declared();
  it.next();
  assert.throws(() => it.return(5), RangeError);
  assert.deepStrictEqual(log, ['return']);
}

{
  const log = [];
  let target;
  function* assigned() { [target = yield 1] = closing(log); }
  const it = assigned();
  it.next();
  it.return(5);
  assert.deepStrictEqual(log, ['return']);
}

{
  const log = [];
  const outer = { [Symbol.iterator]() { return { next: () => ({ value: 0, done: false }), return() { log.push('outer'); return {}; } }; } };
  function* nested() { for (const o of outer) { void o; let [x = yield 1] = closing(log); void x; } }
  const it = nested();
  it.next();
  it.return(5);
  assert.deepStrictEqual(log, ['return', 'outer']);
}

{
  const log = [];
  async function* declared() { let [x = yield 1] = closing(log); void x; }
  const it = declared();
  await it.next();
  assert.deepStrictEqual(await it.return(5), { value: 5, done: true });
  assert.deepStrictEqual(log, ['return']);
}

{
  const resource = (log, name) => ({ [Symbol.dispose]() { log.push('dispose ' + name); } });

  const once = [];
  for (using x = resource(once, 'x'); true;) { void x; once.push('body'); break; }
  once.push('after');
  assert.deepStrictEqual(once, ['body', 'dispose x', 'after']);

  const enclosed = [];
  {
    using outer = resource(enclosed, 'outer');
    void outer;
    for (using x = resource(enclosed, 'x'); true;) { void x; enclosed.push('body'); break; }
    enclosed.push('after');
  }
  assert.deepStrictEqual(enclosed, ['body', 'dispose x', 'after', 'dispose outer']);

  const repeated = [];
  let i = 0;
  for (using x = resource(repeated, 'x'); i < 2; i++) { void x; repeated.push('body' + i); }
  repeated.push('after');
  assert.deepStrictEqual(repeated, ['body0', 'body1', 'dispose x', 'after']);

  const thrown = [];
  try {
    for (using x = resource(thrown, 'x'); true;) { void x; thrown.push('body'); throw new Error('t'); }
  } catch { thrown.push('caught'); }
  assert.deepStrictEqual(thrown, ['body', 'dispose x', 'caught']);

  const awaited = [];
  for (await using x = { async [Symbol.asyncDispose]() { awaited.push('dispose'); } }; true;) { void x; awaited.push('body'); break; }
  awaited.push('after');
  assert.deepStrictEqual(awaited, ['body', 'dispose', 'after']);
}

{
  const seen = [];
  assert.throws(() => {
    using x = { get [Symbol.dispose]() { seen.push(typeof x); return () => {}; } };
    void x;
  }, ReferenceError);

  await assert.rejects(async () => {
    await using x = { get [Symbol.asyncDispose]() { seen.push(typeof x); return () => {}; } };
    void x;
  }, ReferenceError);
  assert.deepStrictEqual(seen, []);
}

{
  for (const source of [
    'switch (1) { case 1: using x = null; }',
    'switch (1) { default: using x = null; }',
    'async function f() { switch (1) { case 1: await using x = null; } }',
  ]) assert.throws(() => new Function(source), SyntaxError);

  for (const source of [
    'switch (1) { case 1: { using x = null; } }',
    'switch (1) { case 1: let using = 1; }',
    'switch (1) { case 1: using; }',
  ]) new Function(source);
}

{
  const sync = { [Symbol.iterator]() { let i = 0; return { next: () => i++ ? { done: true } : { value: 1, done: false } }; } };
  const collect = async (iterable) => { const out = []; for await (const x of iterable) out.push(x); return out; };

  await assert.rejects(collect({ ...sync, [Symbol.asyncIterator]: 0 }), TypeError);
  await assert.rejects(collect({ ...sync, get [Symbol.asyncIterator]() { throw new RangeError('lookup'); } }), RangeError);
  await assert.rejects(collect({ [Symbol.asyncIterator]() { return { get next() { throw new RangeError('next'); } }; } }), RangeError);
  await assert.rejects(collect({ [Symbol.asyncIterator]() { return 5; } }), TypeError);
  assert.deepStrictEqual(await collect({ ...sync, [Symbol.asyncIterator]: null }), [1]);
  assert.deepStrictEqual(await collect({ ...sync, [Symbol.asyncIterator]: undefined }), [1]);
}

{
  const results = (make) => ({ [Symbol.iterator]() { return { next: make }; } });

  const reads = [];
  const finished = results(() => ({ done: true, get value() { reads.push('value'); throw new RangeError('value'); } }));
  for (const x of finished) void x;
  assert.deepStrictEqual([...finished], []);
  const [first] = finished;
  assert.strictEqual(first, undefined);
  assert.deepStrictEqual(reads, []);

  const order = [];
  const failing = results(() => ({ get done() { order.push('done'); throw new RangeError('done'); }, get value() { order.push('value'); return 1; } }));
  assert.throws(() => { for (const x of failing) void x; }, RangeError);
  assert.deepStrictEqual(order, ['done']);

  const wrapped = [];
  for await (const x of results(() => ({ get done() { wrapped.push('done'); return true; }, get value() { wrapped.push('value'); return 1; } }))) void x;
  assert.deepStrictEqual(wrapped, ['done', 'value']);

  const delegated = [];
  function* outer() { return yield* results(() => ({ get done() { delegated.push('done'); return true; }, get value() { delegated.push('value'); return 7; } })); }
  assert.deepStrictEqual(outer().next(), { value: 7, done: true });
  assert.deepStrictEqual(delegated, ['done', 'value']);
}

{
  const builtinOnce = () => { let i = 0; return { [Symbol.iterator]() { return { next: () => i++ ? { done: true } : Math.max }; } }; };
  const sync = [];
  for (const x of builtinOnce()) sync.push(x);
  assert.deepStrictEqual(sync, [undefined]);

  const awaited = [];
  for await (const x of builtinOnce()) awaited.push(x);
  assert.deepStrictEqual(awaited, [undefined]);

  const closer = { [Symbol.iterator]() { return { next: () => ({ value: 1, done: false }), return: () => Math.max }; } };
  for (const x of closer) { void x; break; }
  for await (const x of closer) { void x; break; }

  const asyncCloser = { [Symbol.asyncIterator]() { return { next: () => ({ value: 1, done: false }), return: () => Math.max }; } };
  for await (const x of asyncCloser) { void x; break; }
}

{
  let ofClosure;
  for (const x of (ofClosure = () => x, [1, 2])) void x;
  assert.throws(() => ofClosure(), ReferenceError);

  let inClosure;
  for (const x in (inClosure = () => x, { a: 1 })) void x;
  assert.throws(() => inClosure(), ReferenceError);

  let awaitClosure;
  for await (const x of (awaitClosure = () => x, [1, 2])) void x;
  assert.throws(() => awaitClosure(), ReferenceError);
}

{
  const withNative = (key, next) => ({ [key]() { const native = Math.min; native.next = next; return native; } });
  try {
    for (const x of withNative(Symbol.iterator, () => ({ done: true }))) void x;
    assert.deepStrictEqual([...withNative(Symbol.iterator, () => ({ done: true }))], []);

    function* syncDelegate() { return yield* withNative(Symbol.iterator, () => ({ done: true, value: 'r' })); }
    assert.deepStrictEqual(syncDelegate().next(), { value: 'r', done: true });

    async function* asyncDelegate() { return yield* withNative(Symbol.asyncIterator, () => Promise.resolve({ done: true, value: 'r' })); }
    assert.deepStrictEqual(await asyncDelegate().next(), { value: 'r', done: true });
  } finally {
    delete Math.min.next;
  }
}

console.log('ok');
