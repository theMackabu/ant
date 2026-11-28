class Point {
  constructor(i) {
    this.x = i;
    this.y = i * 2;
    this.label = 'p' + i;
  }
}

function tree(depth) {
  return depth ? { a: depth, b: 'node', c: [depth, depth + 1], left: tree(depth - 1), right: tree(depth - 1) } : { leaf: true };
}

const cyclic = { name: 'root', children: [] };
for (let i = 0; i < 200; i++) cyclic.children.push({ id: i, parent: cyclic });

const sparse = [];
for (let i = 0; i < 2000; i += 7) sparse[i] = { i };

const cases = {
  objects: Array.from({ length: 5000 }, (_, i) => ({ id: i, name: 'item' + i, tags: ['a', 'b'], score: i / 2, ok: true })),
  tree: tree(10),
  numbers: Array.from({ length: 100000 }, (_, i) => i * 1.5),
  strings: Array.from({ length: 50000 }, (_, i) => 'string ' + i),
  classes: Array.from({ length: 5000 }, (_, i) => new Point(i)),
  nullproto: Array.from({ length: 5000 }, (_, i) => Object.assign(Object.create(null), { id: i, v: [i] })),
  maps: new Map(Array.from({ length: 5000 }, (_, i) => [i, { v: i }])),
  primitiveMap: new Map(Array.from({ length: 20000 }, (_, i) => ['k' + i, i])),
  sets: new Set(Array.from({ length: 5000 }, (_, i) => ({ v: i }))),
  typed: { f64: new Float64Array(1 << 16), u8: new Uint8Array(1 << 16), dates: [new Date(0), new Date(1)] },
  sparse,
  cyclic,
  small: { a: 1, b: 'x', c: [1, 2] },
};

const rounds = { small: 300000 };
for (const [name, value] of Object.entries(cases)) {
  const n = rounds[name] || 150;
  const start = Date.now();
  let check = 0;
  for (let r = 0; r < n; r++) check += structuredClone(value) ? 1 : 0;
  console.log(name + ':', Date.now() - start, 'ms', check);
}
