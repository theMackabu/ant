import assert from 'node:assert';

const tick = () => new Promise(resolve => setTimeout(resolve, 5));
const seen = [];

process.on('unhandledRejection', reason => seen.push(`unhandled ${reason.message}`));
process.on('rejectionHandled', promise => seen.push(`handled ${promise instanceof Promise}`));

const late = Promise.reject(new Error('late'));
await tick();
late.catch(() => {});
await tick();

const prompt = Promise.reject(new Error('prompt'));
prompt.catch(() => {});
await tick();

assert.deepStrictEqual(seen, ['unhandled late', 'handled true']);
console.log('rejectionHandled event ok');
