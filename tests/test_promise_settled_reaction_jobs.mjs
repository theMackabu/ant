import assert from 'node:assert';

const pause = () => new Promise(resolve => setTimeout(resolve, 1));

async function order(build) {
  const log = [];
  build(label => () => { log.push(label); });
  await pause();
  return log.join(',');
}

const settled = () => Promise.resolve('value');
const failed = () => { const promise = Promise.reject(new Error('reason')); promise.catch(() => {}); return promise; };

assert.strictEqual(await order(mark => {
  const p = settled();
  p.then(mark('a'));
  queueMicrotask(mark('b'));
  p.then(mark('c'));
}), 'a,b,c');

assert.strictEqual(await order(mark => {
  const p = settled(), q = settled();
  p.then(mark('p1'));
  q.then(mark('q1'));
  p.then(mark('p2'));
  q.then(mark('q2'));
}), 'p1,q1,p2,q2');

assert.strictEqual(await order(mark => {
  const p = failed();
  p.catch(mark('a'));
  queueMicrotask(mark('b'));
  p.catch(mark('c'));
}), 'a,b,c');

assert.strictEqual(await order(mark => {
  let resolve;
  const p = new Promise(r => { resolve = r; });
  p.then(mark('a'));
  p.then(mark('b'));
  resolve();
  queueMicrotask(mark('c'));
  p.then(mark('d'));
}), 'a,b,c,d');

assert.strictEqual(await order(mark => {
  let resolve;
  const p = new Promise(r => { resolve = r; });
  p.then(mark('a'));
  queueMicrotask(mark('b'));
  p.then(mark('c'));
  resolve();
}), 'b,a,c');

assert.strictEqual(await order(mark => {
  const p = settled();
  p.then(() => {
    p.then(mark('a'));
    queueMicrotask(mark('b'));
    p.then(mark('c'));
  });
  p.then(mark('d'));
}), 'd,a,b,c');

assert.strictEqual(await order(mark => {
  const p = settled();
  p.then(mark('a'));
  queueMicrotask(mark('b'));
  (async () => { await p; mark('c')(); })();
}), 'a,b,c');

assert.strictEqual(await order(mark => {
  const p = failed();
  p.catch(mark('a'));
  queueMicrotask(mark('b'));
  (async () => { try { await p; } catch { mark('c')(); } })();
}), 'a,b,c');

assert.strictEqual(await order(mark => {
  const p = settled();
  p.then(mark('a'));
  Promise.resolve().then(mark('b')).then(mark('c'));
  Promise.all([p]).then(mark('all'));
}), 'a,b,c,all');

assert.strictEqual(await order(mark => {
  const p = settled();
  p.then(mark('a'));
  Promise.all([p]).then(mark('all'));
  p.then(mark('b')).then(mark('c'));
}), 'a,b,all,c');

assert.strictEqual(await order(mark => {
  const p = settled();
  new Promise(resolve => resolve(p)).then(mark('adopted'));
  p.then(mark('a'));
  Promise.resolve().then(mark('b')).then(mark('c'));
}), 'a,b,c,adopted');

assert.strictEqual(await order(mark => {
  const p = settled();
  p.then(mark('a'));
  Promise.resolve().then(mark('b')).then(mark('c'));
  p.then().then(mark('d'));
}), 'a,b,c,d');

assert.strictEqual(await order(mark => {
  const p = settled();
  p.finally(mark('a'));
  queueMicrotask(mark('b'));
  p.finally(mark('c'));
}), 'a,b,c');

assert.strictEqual(await order(mark => {
  const p = settled();
  for (let i = 0; i < 4; i++) {
    p.then(mark(String(i)));
    queueMicrotask(mark('q'));
  }
}), '0,q,1,q,2,q,3,q');

{
  const p = settled();
  let ran = 0;
  for (let i = 0; i < 20000; i++) p.then(() => { ran++; });
  await pause();
  assert.strictEqual(ran, 20000);
  for (let i = 0; i < 20000; i++) queueMicrotask(() => { ran++; });
  await pause();
  assert.strictEqual(ran, 40000);
}

console.log('settled promise reaction jobs ok');
