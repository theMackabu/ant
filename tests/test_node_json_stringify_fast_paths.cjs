const assert = require('node:assert');

function chain(depth, leaf) {
  let value = leaf;
  for (let i = 0; i < depth; i++) value = i % 2 ? [value, i] : { k: value, i };
  return value;
}

function expectedChain(depth, leaf) {
  let text = JSON.stringify(leaf);
  for (let i = 0; i < depth; i++) text = i % 2 ? `[${text},${i}]` : `{"k":${text},"i":${i}}`;
  return text;
}

for (const depth of [0, 1, 2, 31, 32, 33, 127, 128, 129, 400, 1500]) {
  assert.strictEqual(JSON.stringify(chain(depth, 'leaf')), expectedChain(depth, 'leaf'), `nesting depth ${depth}`);
}

for (const depth of [1, 2, 31, 32, 33, 64, 128, 129, 400, 900]) {
  const root = { name: 'root' };
  let cur = root;
  for (let i = 0; i < depth; i++) cur = cur['c' + (i % 3)] = i % 2 ? { i } : { list: [i] };
  cur.back = [1, root];
  assert.throws(() => JSON.stringify(root), TypeError, `object cycle at depth ${depth}`);

  const mid = { tail: null };
  let inner = mid;
  for (let i = 0; i < depth; i++) {
    const next = { tail: null };
    inner.tail = [i, next];
    inner = next;
  }
  inner.tail = mid;
  assert.throws(() => JSON.stringify({ before: 1, holder: [mid] }), TypeError, `inner cycle at depth ${depth}`);
}

{
  const shared = { v: 1 };
  assert.strictEqual(
    JSON.stringify({ a: shared, b: shared, c: [shared, shared] }),
    '{"a":{"v":1},"b":{"v":1},"c":[{"v":1},{"v":1}]}'
  );

  const a = { x: 1 };
  a.b = { toJSON() { return a; } };
  assert.throws(() => JSON.stringify(a), TypeError);

  const inner = { p: {} };
  inner.p.q = [inner];
  assert.throws(() => JSON.stringify({ a: { toJSON() { return { w: inner }; } } }), TypeError);

  const root = { when: new Date(0), kids: [] };
  root.kids.push({ a: { b: root.kids } });
  assert.throws(() => JSON.stringify(root), TypeError);

  const reassigned = {};
  reassigned.items = [{ toJSON() { reassigned.items = 0; return 1; } }, reassigned];
  assert.throws(() => JSON.stringify(reassigned), TypeError);

  const emptied = { a: 1 };
  emptied.list = [{ get g() { delete emptied.list; return 1; } }, [emptied]];
  assert.throws(() => JSON.stringify(emptied), TypeError);

  const truncated = [1];
  truncated.push({ toJSON() { truncated.length = 3; return 2; } }, { deep: [truncated] }, 4);
  assert.throws(() => JSON.stringify(truncated), TypeError);

  const later = { a: [{ toJSON() { return 1; } }], b: { c: { d: [] } } };
  later.b.c.d.push({ e: later.b });
  assert.throws(() => JSON.stringify(later), TypeError);

  const sibling = { deep: chain(520, 1), loop: { text: 'x'.repeat(4096) } };
  sibling.loop.self = sibling.loop;
  assert.throws(() => JSON.stringify(sibling), TypeError);
}

{
  const p = { a: 1, b: { toJSON() { delete p.c; p.z = 9; p.a = 5; return 2; } }, c: 3, d: 4 };
  assert.strictEqual(JSON.stringify(p), '{"a":1,"b":2,"d":4}');

  const g = { a: [{ k: { toJSON() { delete g.b; g.n = 1; return 'x'; } } }], b: 2, c: 3 };
  assert.strictEqual(JSON.stringify(g), '{"a":[{"k":"x"}],"c":3}');

  const o = { a: 1, get b() { o.c = 'changed'; delete o.d; return 2; }, c: 3, d: 4, e: 5 };
  assert.strictEqual(JSON.stringify(o), '{"a":1,"b":2,"c":"changed","e":5}');

  const outer = {
    first: 1,
    mid: [{ in: { get x() { outer.last = 'L2'; outer.added = 1; delete outer.gone; return 0; } } }],
    gone: 1,
    last: 'L',
  };
  assert.strictEqual(JSON.stringify(outer), '{"first":1,"mid":[{"in":{"x":0}}],"last":"L2"}');

  const late = { n: 2 };
  const adds = { x: { toJSON() { late.toJSON = () => 'B'; return 0; } }, a: { n: 1 }, b: late, c: { n: 3 } };
  assert.strictEqual(JSON.stringify(adds), '{"x":0,"a":{"n":1},"b":"B","c":{"n":3}}');

  const viaProto = { x: { toJSON() { Object.prototype.toJSON = function () { return 'P'; }; return 0; } }, y: { n: 1 }, z: [1] };
  try {
    assert.strictEqual(JSON.stringify(viaProto), '{"x":0,"y":"P","z":"P"}');
  } finally {
    delete Object.prototype.toJSON;
  }
  assert.strictEqual(JSON.stringify({ y: { n: 1 }, z: [1] }), '{"y":{"n":1},"z":[1]}');

  Array.prototype.toJSON = function () { return 'A' + this.length; };
  try {
    assert.strictEqual(JSON.stringify({ a: [1, 2], b: [[3]] }), '{"a":"A2","b":"A1"}');
  } finally {
    delete Array.prototype.toJSON;
  }
  assert.strictEqual(JSON.stringify({ a: [1, 2], b: [[3]] }), '{"a":[1,2],"b":[[3]]}');
}

{
  const shrink = [1, { toJSON() { shrink.length = 2; return 't'; } }, 3, 4, 5];
  assert.strictEqual(JSON.stringify(shrink), '[1,"t",null,null,null]');

  const grow = [1, { toJSON() { grow.push(9, 9); return 't'; } }, 3];
  assert.strictEqual(JSON.stringify(grow), '[1,"t",3]');

  assert.strictEqual(JSON.stringify([1, , 3, , ,]), '[1,null,3,null,null]');

  let reads = 0;
  Object.defineProperty(Array.prototype, 1, { get() { return ++reads; }, configurable: true });
  try {
    assert.strictEqual(JSON.stringify({ a: [0, , 2], b: [[, ,]] }), '{"a":[0,1,2],"b":[[null,2]]}');
  } finally {
    delete Array.prototype[1];
  }

  const extra = [1, 2];
  extra.x = 5;
  assert.strictEqual(JSON.stringify({ extra }), '{"extra":[1,2]}');

  const own = [1, 2];
  own.toJSON = () => 'own';
  assert.strictEqual(JSON.stringify([own, [own]]), '["own",["own"]]');
}

{
  class Point {
    constructor(x) { this.x = x; this.y = [x]; }
    get z() { return 1; }
  }
  class Tagged extends Point {
    toJSON() { return 'T' + this.x; }
  }
  assert.strictEqual(
    JSON.stringify([new Point(1), new Point(2), new Tagged(3), new Point(4), { p: new Point(5) }]),
    '[{"x":1,"y":[1]},{"x":2,"y":[2]},"T3",{"x":4,"y":[4]},{"p":{"x":5,"y":[5]}}]'
  );

  assert.strictEqual(
    JSON.stringify([{ a: 1 }, new String('ab'), new Number(7), new Boolean(true), { n: new Number(1.5) }]),
    '[{"a":1},"ab",7,true,{"n":1.5}]'
  );

  const bare = Object.create(null);
  bare.a = 1;
  bare.b = [bare.a];
  assert.strictEqual(JSON.stringify([bare, { n: bare }]), '[{"a":1,"b":[1]},{"n":{"a":1,"b":[1]}}]');

  assert.strictEqual(
    JSON.stringify({ b: 1, 2: 'two', a: 2, 1: 'one', '01': 'x', '-1': 'm', 10: 't' }),
    '{"1":"one","2":"two","10":"t","b":1,"a":2,"01":"x","-1":"m"}'
  );
  assert.strictEqual(JSON.stringify([{ z: { 5: 5, y: 1, 3: 3 } }, { 0: [] }]), '[{"z":{"3":3,"5":5,"y":1}},{"0":[]}]');

  const hidden = { a: 1, [Symbol('s')]: 2, f() {}, u: undefined, s: Symbol('v') };
  Object.defineProperty(hidden, 'h', { value: 3, enumerable: false });
  Object.defineProperty(hidden, 'v', { value: 4, enumerable: true });
  assert.strictEqual(JSON.stringify([hidden, [undefined, () => 1, Symbol('q')]]), '[{"a":1,"v":4},[null,null,null]]');

  const holes = { a: 1, b: 2, c: 3, d: 4 };
  delete holes.b;
  delete holes.d;
  holes.e = 5;
  assert.strictEqual(JSON.stringify({ holes }), '{"holes":{"a":1,"c":3,"e":5}}');
}

function escapeReference(text) {
  let out = '"';
  for (let i = 0; i < text.length; i++) {
    const unit = text.charCodeAt(i);
    const ch = text[i];
    if (ch === '"') out += '\\"';
    else if (ch === '\\') out += '\\\\';
    else if (ch === '\n') out += '\\n';
    else if (ch === '\r') out += '\\r';
    else if (ch === '\t') out += '\\t';
    else if (ch === '\b') out += '\\b';
    else if (ch === '\f') out += '\\f';
    else if (unit < 0x20) out += '\\u' + unit.toString(16).padStart(4, '0');
    else if (unit >= 0xd800 && unit <= 0xdbff && i + 1 < text.length && text.charCodeAt(i + 1) >= 0xdc00 && text.charCodeAt(i + 1) <= 0xdfff) out += ch + text[++i];
    else if (unit >= 0xd800 && unit <= 0xdfff) out += '\\u' + unit.toString(16);
    else out += ch;
  }
  return out + '"';
}

{
  const pieces = ['', '"', '\\', '\n', '\t', '\u0001', '\u001f', '\u007f', 'é', '中', '😀', '\ud800', '\udc00', '\ud7ff', '\ue000'];
  for (let length = 0; length <= 70; length++) {
    for (let at = 0; at <= length; at += length < 20 ? 1 : 7) {
      for (const piece of pieces) {
        const text = 'a'.repeat(at) + piece + 'b'.repeat(length - at);
        const expected = escapeReference(text);
        assert.strictEqual(JSON.stringify(text), expected, `string ${length}/${at}/${piece.codePointAt(0)}`);
        assert.strictEqual(JSON.stringify([text]), `[${expected}]`);
        assert.strictEqual(JSON.stringify({ [text]: text }), `{${expected}:${expected}}`);
        assert.strictEqual(JSON.stringify(text).length, expected.length);
      }
    }
  }

  const dense = '"\\\n\t"\\\n\t'.repeat(9) + 'tail' + '"'.repeat(17) + 'é"\\'.repeat(11);
  assert.strictEqual(JSON.stringify(dense), escapeReference(dense));

  let rope = '';
  for (let i = 0; i < 12; i++) rope += 'part' + i + (i % 3 ? '"' : 'é');
  assert.strictEqual(JSON.stringify([rope, rope, { rope }]), `[${escapeReference(rope)},${escapeReference(rope)},{"rope":${escapeReference(rope)}}]`);
}

{
  const samples = [];
  let seed = 12345;
  const next = () => (seed = (seed * 1664525 + 1013904223) >>> 0);
  const bits = new Float64Array(1);
  const words = new Uint32Array(bits.buffer);

  for (let i = 0; i < 4000; i++) {
    words[0] = next();
    words[1] = next();
    samples.push(bits[0]);
    samples.push((next() % 2000000 - 1000000) / [1, 10, 100, 1000, 1e6, 1e7, 8, 3][next() % 8]);
    samples.push((next() % 1000) * Math.pow(10, (next() % 50) - 25));
  }
  samples.push(
    0, -0, 1, -1, 9, 10, 99, 100, 99999999, 100000000, 100000001, 1234567890123,
    9007199254740991, 9007199254740992, -9007199254740992, 9007199254740994, 1e16, 1e20, 1e21, 1e22,
    1e-6, 1e-7, 0.000001, 0.0000001, 0.1, 0.5, 1.5, -2.25, 0.30000000000000004, 123456.789, 999999.999999,
    999999999.999999, 1000000000.5, 5e-324, 1.7976931348623157e308, 4294967295, 4294967296, -2147483648,
    123456789012345680000, 0.000001234567, 1 / 3, 100.5, 12345678.9
  );

  for (const value of samples) {
    const expected = Number.isFinite(value) ? String(value === 0 ? 0 : value) : 'null';
    assert.strictEqual(JSON.stringify(value), expected, `number ${value}`);
    assert.strictEqual(JSON.stringify({ v: value, w: [value, value] }), `{"v":${expected},"w":[${expected},${expected}]}`);
  }

  assert.strictEqual(JSON.stringify([NaN, Infinity, -Infinity, -0]), '[null,null,null,0]');
}

{
  const value = { a: [1, [], {}, [{}], { b: 'x', c: [2, { d: null }] }], e: {}, f: [], g: 'é', h: { toJSON() { return [1, { z: 1 }]; } } };
  assert.strictEqual(
    JSON.stringify(value, null, 2),
    '{\n  "a": [\n    1,\n    [],\n    {},\n    [\n      {}\n    ],\n    {\n      "b": "x",\n      "c": [\n        2,\n        {\n          "d": null\n        }\n      ]\n    }\n  ],\n  "e": {},\n  "f": [],\n  "g": "é",\n  "h": [\n    1,\n    {\n      "z": 1\n    }\n  ]\n}'
  );
  assert.strictEqual(JSON.stringify({ a: [1, { b: 2 }] }, null, '-é-'), '{\n-é-"a": [\n-é--é-1,\n-é--é-{\n-é--é--é-"b": 2\n-é--é-}\n-é-]\n}');
  assert.strictEqual(JSON.stringify({ a: [1, { b: 2 }], c: 'x' }, (k, v) => (typeof v === 'number' ? v * 2 : v)), '{"a":[2,{"b":4}],"c":"x"}');
  assert.strictEqual(JSON.stringify({ a: [1, { b: 2, a: 3 }], b: { a: 1, z: 2 }, z: 1 }, ['a', 'b']), '{"a":[1,{"a":3,"b":2}],"b":{"a":1}}');
}

{
  for (let size = 300; size < 900; size += 7) {
    const value = ['x'.repeat(size), 1, [], {}, 'y', { ['k'.repeat(size % 40)]: 'v'.repeat(size), z: [true, false, null] }];
    const text = JSON.stringify(value);
    assert.deepStrictEqual(JSON.parse(text), value, `round trip at ${size}`);
  }

  const rows = Array.from({ length: 3000 }, (_, i) => ({
    id: i, name: 'n' + i, tags: ['a', 'bb', 'ccc'], pos: { x: i / 4, y: -i - 1 }, ok: i % 2 === 0, none: null,
  }));
  const text = JSON.stringify(rows);
  assert.strictEqual(text.length, rows.reduce((sum, row) => sum + JSON.stringify(row).length, 0) + rows.length + 1);
  assert.deepStrictEqual(JSON.parse(text), rows);

  const mixed = Array.from({ length: 500 }, (_, i) => {
    const row = {};
    for (let k = 0; k < 6; k++) row['k' + ((i * 7 + k * 13) % 97)] = k;
    return row;
  });
  assert.deepStrictEqual(JSON.parse(JSON.stringify(mixed)), mixed);
}

{
  const units = text => {
    let count = 0;
    for (const ch of text) count += ch.codePointAt(0) > 0xffff ? 2 : 1;
    return count;
  };

  for (const piece of ['é', '中', '😀', 'aé', 'é中😀', '\u07ff\u0800\uffff']) {
    for (let before = 0; before < 40; before += 3) {
      const text = JSON.parse(JSON.stringify('p'.repeat(before) + piece.repeat(5) + 'q'.repeat(before % 11)));
      assert.strictEqual(text.length, units(text));
      assert.strictEqual(JSON.stringify([text, text]).length, units(text) * 2 + 7);
    }
  }

  const lone = JSON.parse('"ab\\ud800cd\\udc00ef\\ud83d\\ude00"');
  assert.strictEqual(lone.length, 10);
  assert.strictEqual(JSON.stringify(lone), '"ab\\ud800cd\\udc00ef😀"');
  assert.strictEqual(JSON.stringify(lone).length, 22);
}

{
  const check = (text, expected) => {
    const parsed = JSON.parse(text);
    assert.deepStrictEqual(parsed, expected);
    assert.ok(Array.isArray(parsed));
    parsed.push(1);
    assert.strictEqual(parsed.length, expected.length + 1);
  };

  check('[1,2,3]', [1, 2, 3]);
  check('[1,2,3,4]', [1, 2, 3, 4]);
  check('[1,2.5,-3,1e3,4e-2,0]', [1, 2.5, -3, 1000, 0.04, 0]);
  check('[1,2,3,"x",5]', [1, 2, 3, 'x', 5]);
  check('[1,2,3,null,5]', [1, 2, 3, null, 5]);
  check('[[1,2,3,4],[5,6,7,8]]', [[1, 2, 3, 4], [5, 6, 7, 8]]);
  check('[1,2,3,4,{"a":1}]', [1, 2, 3, 4, { a: 1 }]);
  check('[18446744073709551615,9223372036854775807,-9223372036854775808,0]', [18446744073709551615, 9223372036854775807, -9223372036854775808, 0]);

  assert.ok(Object.is(JSON.parse('[1,-0,3,4]')[1], -0));
  assert.ok(Object.is(JSON.parse('[0,1,2,3]')[0], 0));

  const many = Array.from({ length: 5000 }, (_, i) => (i % 7 ? i : -(i + 1) / 3));
  assert.deepStrictEqual(JSON.parse(JSON.stringify(many)), many);
}

{
  const nest = (depth, array, tail) => {
    const root = array ? [] : {};
    let cur = root;
    for (let i = 1; i < depth; i++) {
      const next = array ? [] : {};
      if (array) cur.push(next);
      else cur.a = next;
      cur = next;
    }
    if (tail) {
      if (array) cur.push(tail(root));
      else cur.a = tail(root);
    }
    return root;
  };

  for (const depth of [2001, 5000, 150000]) {
    assert.strictEqual(
      JSON.stringify(nest(depth, false)),
      '{"a":'.repeat(depth - 1) + '{}' + '}'.repeat(depth - 1),
      `objects nested ${depth} deep`
    );
    assert.strictEqual(
      JSON.stringify(nest(depth, true)),
      '['.repeat(depth) + ']'.repeat(depth),
      `arrays nested ${depth} deep`
    );
  }

  for (const depth of [2001, 5000]) {
    assert.throws(() => JSON.stringify(nest(depth, false, (root) => root)), TypeError, `object cycle ${depth} deep`);
    assert.throws(() => JSON.stringify(nest(depth, true, (root) => root)), TypeError, `array cycle ${depth} deep`);
  }

  for (const depth of [40, 3000]) {
    const holder = { first: { toJSON: () => 1 } };
    holder.rest = nest(depth, false, () => holder);
    assert.throws(() => JSON.stringify(holder), TypeError, `cycle ${depth} deep after toJSON`);

    const clean = { first: { toJSON: () => 1 }, rest: nest(depth, true) };
    assert.strictEqual(
      JSON.stringify(clean),
      '{"first":1,"rest":' + '['.repeat(depth) + ']'.repeat(depth) + '}',
      `nesting ${depth} deep after toJSON`
    );
  }

  assert.throws(() => JSON.stringify({ toJSON: function self() { return { next: { toJSON: self } }; } }), RangeError);
}

console.log('ok');
