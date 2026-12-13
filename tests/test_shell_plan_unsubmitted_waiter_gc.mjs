import assert from 'node:assert';
import ops from 'ant:internal/shell_ops';

const turn = () => new Promise(resolve => setImmediate(resolve));
const waitOn = async promise => { await promise; };

async function round() {
  for (let i = 0; i < 2000; i++) waitOn(ops.spawned(ops.plan(process.cwd(), undefined, undefined)));
  await turn();
}

for (let r = 0; r < 40; r++) await round();
const before = process.memoryUsage().rss;
for (let r = 0; r < 160; r++) await round();
const grown = (process.memoryUsage().rss - before) / 1048576;

assert.ok(grown < 48, `waiters on unsubmitted shell plans grew memory by ${grown.toFixed(0)} MB`);
console.log('unsubmitted shell plan waiters are collected');
