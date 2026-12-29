const assert = require('node:assert');

let open = 0;
const connect = async () => { open++; return { query: async (i) => [i, i + 1], close: async () => { open--; } }; };

const warm = [
  async (n) => { let t = 0; for (let i = 0; i < n; i++) { if (i % 3) t += i; else t ^= i; t = (t * 3 + (await i)) % 1009; } return t; },
  async (n) => { let t = 1, u = 2; for (let i = 0; i < n; i++) { try { if (i === 7) continue; t += await i; } catch { u++; } u = (u * t + i) % 977; } return t + u; },
  async (n) => { const o = { a: 1, b: 2 }; for (let i = 0; i < n; i++) { o.a = (o.a + o.b * i) % 1009; o.b = (o.b + (await o.a)) % 31; } return o.a; },
];

async function drain(jobs, limit) {
  let total = 0;
  for (const job of jobs) {
    if (total > limit) break;
    const connection = await connect();
    try {
      for (const row of await connection.query(job)) total += row;
    } finally {
      await connection.close();
    }
  }
  return total;
}

function expected(jobs, limit) {
  let total = 0;
  for (const job of jobs) {
    if (total > limit) break;
    total += job + job + 1;
  }
  return total;
}

(async () => {
  for (const run of warm) for (let r = 0; r < 1500; r++) await run(12);
  const jobs = [1, 2, 3, 4, 5, 6, 7, 8];
  for (let r = 0; r < 3000; r++) assert.strictEqual(await drain(jobs, r % 60), expected(jobs, r % 60), `call ${r}`);
  assert.strictEqual(open, 0);
  console.log('ok');
})();
