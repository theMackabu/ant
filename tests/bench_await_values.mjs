const iterations = Number(process.argv[2] || 200_000);
const rounds = Number(process.argv[3] || 5);

class Box {
  constructor(value) { this.value = value; }
}

const plain = { value: 1 };
const boxed = new Box(1);
const settled = Promise.resolve(plain);
const thenable = { then(resolve) { resolve(plain); } };
const shapes = Array.from({ length: 12 }, (_, i) => ({ ['k' + i]: i, value: 1 }));
const manyShapes = Array.from({ length: 300 }, (_, i) => ({ ['m' + i]: i, value: 1 }));

const cases = {
  async 'plain object'() { let sum = 0; for (let i = 0; i < iterations; i++) sum += (await plain).value; return sum; },
  async 'class instance'() { let sum = 0; for (let i = 0; i < iterations; i++) sum += (await boxed).value; return sum; },
  async 'rotating shapes'() { let sum = 0; for (let i = 0; i < iterations; i++) sum += (await shapes[i % shapes.length]).value; return sum; },
  async 'many shapes'() { let sum = 0; for (let i = 0; i < iterations; i++) sum += (await manyShapes[i % manyShapes.length]).value; return sum; },
  async 'fresh object'() { let sum = 0; for (let i = 0; i < iterations; i++) sum += (await { value: 1 }).value; return sum; },
  async 'settled promise'() { let sum = 0; for (let i = 0; i < iterations; i++) sum += (await settled).value; return sum; },
  async 'primitive'() { let sum = 0; for (let i = 0; i < iterations; i++) sum += await 1; return sum; },
  async 'thenable'() { let sum = 0; for (let i = 0; i < iterations / 4; i++) sum += (await thenable).value; return sum; },
  async 'Promise.resolve(plain)'() { let sum = 0; for (let i = 0; i < iterations; i++) sum += (await Promise.resolve(plain)).value; return sum; },
  async 'async return plain'() { const get = async () => plain; let sum = 0; for (let i = 0; i < iterations; i++) sum += (await get()).value; return sum; },
};

for (const [name, run] of Object.entries(cases)) {
  const times = [];
  let checksum = 0;
  for (let round = 0; round < rounds; round++) {
    const start = performance.now();
    checksum += await run();
    times.push(performance.now() - start);
  }
  times.sort((a, b) => a - b);
  console.log(`${name.padEnd(24)} ${times[rounds >> 1].toFixed(2)} ms  (${checksum})`);
}
