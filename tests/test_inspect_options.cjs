const assert = require('node:assert');
const { inspect, format, formatWithOptions, styleText } = require('node:util');
const { spawnSync } = require('node:child_process');

const flat = (text) => text.replace(/\s+/g, ' ');
const colors = (text) => flat(text).replace(/\x1b\[(\d+)m/g, '<$1>');
const is = (value, options, expected) => assert.strictEqual(flat(inspect(value, options)), expected);
const colored = (value, expected, options) => assert.strictEqual(colors(inspect(value, { colors: true, ...options })), expected);
const { custom } = inspect;

assert.strictEqual(custom, Symbol.for('nodejs.util.inspect.custom'));
class Point {
  constructor(x) { this.x = x; }
  [custom](depth, options, nested) { return `<${depth} ${nested === inspect} ${nested(this.x, options)}>`; }
}
is(new Point(1), {}, '<2 true 1>');
is({ a: [new Point('b')] }, {}, "{ a: [ <0 true 'b'> ] }");
is(new Point(1), { depth: 5 }, '<5 true 1>');
is(new Point(1), { depth: null }, '<null true 1>');
is(new Point(1), { depth: Infinity }, '<Infinity true 1>');
is(new Point(1), { customInspect: false }, 'Point { x: 1 }');
is(Point.prototype, {}, '{}');
assert.strictEqual(format('%O', new Point(1)), '<2 true 1>');
assert.strictEqual(format('a', new Point(1)), 'a <2 true 1>');

const returning = (value) => ({ [custom]: () => value });
for (const [value, expected] of [[5, '5'], [undefined, 'undefined'], [null, 'null'], [5n, '5n'], ['"raw"', '"raw"'], [{ a: 'x' }, "{ a: 'x' }"], [[1, 'x'], "[ 1, 'x' ]"], [returning('inner'), 'inner']])
  is(returning(value), {}, expected);
is({ a: 1, [custom]() { return this; } }, {}, '{ a: 1, Symbol(nodejs.util.inspect.custom): [Function: [nodejs.util.inspect.custom]] }');
is({ [custom]: 5 }, {}, '{ Symbol(nodejs.util.inspect.custom): 5 }');
is(Object.assign([1], returning('array')), {}, 'array');
is(Object.assign(() => {}, returning('function')), {}, 'function');
is(class { static [custom]() { return 'static'; } }, {}, 'static');
is(new (class extends Map { [custom]() { return 'map'; } })(), {}, 'map');
is(Object.assign(Promise.resolve(), returning('promise')), {}, 'promise');
is({ get [custom]() { return () => 'getter'; } }, {}, 'getter');

const failing = { [custom]() { throw new RangeError('broken'); } };
for (const run of [() => inspect(failing), () => inspect([failing]), () => format('%O', failing), () => console.log(failing)]) assert.throws(run, { name: 'RangeError', message: 'broken' });
assert.strictEqual(inspect(1), '1');

let calls = 0;
is({ text: 'x'.repeat(5000), last: { [custom]() { calls++; return 'once'; } }, get value() { calls++; return 1; } }, { getters: true }, `{ text: '${'x'.repeat(5000)}', last: once, value: [Getter: 1] }`);
assert.strictEqual(calls, 2);

const printed = spawnSync(process.execPath, ['-e', `
  let calls = 0;
  const growing = { [Symbol.for('nodejs.util.inspect.custom')]: () => 'y'.repeat(calls++ * 400 + 500) };
  console.log(Object.assign(new Error('x'), { stack: 'Error: x', growing, last: 1 }));
  console.log(calls);
`], { encoding: 'utf8' }).stdout;
assert.match(flat(printed), /growing: y{500},? last: 1 .*1 $/);

let seen;
inspect({ [custom](depth, options) { seen = options; return ''; } }, { depth: 7, extra: 1, maxArrayLength: null });
const { stylize, ...settings } = seen;
assert.deepStrictEqual(Object.keys(settings).sort(), ['breakLength', 'colors', 'compact', 'customInspect', 'depth', 'extra', 'getters', 'maxArrayLength', 'maxStringLength', 'numericSeparator', 'showHidden', 'showProxy', 'sorted']);
assert.deepStrictEqual([settings.depth, settings.extra, settings.maxArrayLength, settings.colors, settings.customInspect], [7, 1, null, false, true]);
assert.strictEqual(stylize('text', 'special'), 'text');
colored({ [custom]: (depth, options) => options.stylize('a', 'special') + options.stylize('b', 'unknown') + options.stylize('c', 'number') }, '<36>a<39>b<33>c<39>');

is(new String('ab'), {}, "[String: 'ab']");
is([new Number(-0), new Boolean(false), Object(Symbol('q')), Object(5n)], {}, '[ [Number: -0], [Boolean: false], [Symbol: Symbol(q)], [BigInt: 5n] ]');
is(Object.assign(new String('ab'), { z: 1 }), {}, "[String: 'ab'] { z: 1 }");
is(new (class Name extends String {})('ab'), {}, "[String (Name): 'ab']");
is(Object.setPrototypeOf(new Number(1), null), {}, '[Number (null prototype): 1]');
is(new String('abcdef'), { maxStringLength: 2 }, "[String: 'ab'... 4 more characters]");
is({ a: Object.assign(new Number(1), { z: 1 }) }, { depth: 0 }, '{ a: [Number] }');

const map = new Map([[1, 'a'], [2, 'b']]), set = new Set([1, 2, 3]), keys = map.keys();
is(map.entries(), {}, "[Map Entries] { [ 1, 'a' ], [ 2, 'b' ] }");
is(map.values(), {}, "[Map Iterator] { 'a', 'b' }");
is(set.values(), { maxArrayLength: 1 }, '[Set Iterator] { 1, ... 2 more items }');
is(set.entries(), { maxArrayLength: 1 }, '[Set Entries] { [ 1, 1 ], ... 2 more items }');
keys.next();
is(keys, {}, '[Map Iterator] { 2 }');
assert.deepStrictEqual([...keys], [2]);

const accessors = { get a() { return 1; }, get b() { return { c: 1 }; }, set b(value) {}, set d(value) {} };
is(accessors, {}, '{ a: [Getter], b: [Getter/Setter], d: [Setter] }');
is(accessors, { getters: true }, '{ a: [Getter: 1], b: [Getter/Setter] { c: 1 }, d: [Setter] }');
is(accessors, { getters: 'get' }, '{ a: [Getter: 1], b: [Getter/Setter], d: [Setter] }');
is(accessors, { getters: 'set' }, '{ a: [Getter], b: [Getter/Setter] { c: 1 }, d: [Setter] }');
is(Object.defineProperty([1, 2], 0, { get: () => 5, enumerable: true }), { getters: true }, '[ [Getter: 5], 2 ]');
is(Object.defineProperty({}, 'h', { get: () => 1 }), { getters: true, showHidden: true }, '{ [h]: [Getter: 1] }');
assert.match(inspect({ get a() { throw new Error('broken'); } }, { getters: true }), /\[Getter: <Inspection threw \(.*broken/s);

for (const [value, expected] of [[1234, '1_234'], [-1234567.1234, '-1_234_567.123_4'], [123, '123'], [0.1234, '0.123_4'], [1e21, '1e+21'], [NaN, 'NaN'], [-0, '-0'], [1234567n, '1_234_567n'], [123n, '123n']])
  is(value, { numericSeparator: true }, expected);

colored({ a: 1, b: 'x', c: true, d: undefined, e: null }, "{ a: <33>1<39>, b: <32>'x'<39>, c: <33>true<39>, d: <90>undefined<39>, e: <1>null<22> }");
colored([5n, Symbol('q'), new Date(0), () => {}, , ], '[ <33>5n<39>, <32>Symbol(q)<39>, <35>1970-01-01T00:00:00.000Z<39>, <36>[Function (anonymous)]<39>, <90><1 empty item><39> ]');
colored({ 'a-b': 1, [Symbol('k')]: 2 }, "{ <32>'a-b'<39>: <33>1<39>, <32>Symbol(k)<39>: <33>2<39> }");
colored('abcdef', "<32>'ab'<39>... 4 more characters", { maxStringLength: 2 });
colored({ a: { b: 1 } }, '{ a: <36>[Object]<39> }', { depth: 0 });
colored(new Number(3), '<33>[Number: 3]<39>');
const loop = {};
loop.self = loop;
colored(loop, '<36><ref *1><39> { self: <36>[Circular *1]<39> }');
assert.strictEqual(colors(inspect({ a: 1 }, false, null, true)), '{ a: <33>1<39> }');
assert.strictEqual(colors(formatWithOptions({ colors: true }, '%O', { a: 1 })), '{ a: <33>1<39> }');
assert.deepStrictEqual([inspect.colors.red, inspect.styles.number, Object.keys(inspect)], [[31, 39], 'yellow', ['custom', 'colors', 'styles']]);
inspect.styles.number = 'red';
colored(1, '<31>1<39>');
inspect.styles.number = 'yellow';
assert.strictEqual(styleText('redBright', 'x', { validateStream: false }), '\x1b[91mx\x1b[39m');

const nested = { a: 1, b: { c: [1, 2, 3, 4, 5, 6] }, d: 2, e: 3, f: new Map([[1, { g: 1 }]]) };
assert.strictEqual(inspect(nested, { breakLength: Infinity }), '{ a: 1, b: { c: [ 1, 2, 3, 4, 5, 6 ] }, d: 2, e: 3, f: Map(1) { 1 => { g: 1 } } }');
assert.ok(inspect(nested, { breakLength: Infinity, compact: false }).includes('\n'));

const deep = { a: { b: 1 } };
assert.strictEqual(inspect.defaultOptions, inspect.defaultOptions);
inspect.defaultOptions.depth = 0;
is(deep, {}, '{ a: [Object] }');
assert.strictEqual(flat(format(deep)), '{ a: [Object] }');
is(deep, { depth: 1 }, '{ a: { b: 1 } }');
inspect.defaultOptions = { depth: 2, maxArrayLength: 1 };
is([1, 2], {}, '[ 1, ... 1 more item ]');
inspect.defaultOptions = { maxArrayLength: 100 };
is([1, 2], {}, '[ 1, 2 ]');
assert.throws(() => { inspect.defaultOptions = null; }, { code: 'ERR_INVALID_ARG_TYPE' });
assert.throws(() => formatWithOptions(5, 'a'), { code: 'ERR_INVALID_ARG_TYPE' });
is(deep, Object.create({ depth: 0 }), '{ a: { b: 1 } }');
is(deep, new Proxy({ depth: 0 }, {}), '{ a: [Object] }');
console.log('ok');
