const assert = require('node:assert');

const parents = {
  plain: () => class { constructor(...given) { this.given = given; } },
  counting: () => class { constructor() { this.given = [...arguments]; } },
  named: () => class { constructor(a, b, c) { this.given = [a, b, c].slice(0, arguments.length); } },
  strict: () => class { constructor(a) { if (arguments.length !== 3) throw new RangeError('lost ' + arguments.length); this.given = [...arguments]; this.first = a; } },
};

const children = {
  implicit: (Parent) => class extends Parent { },
  fields: (Parent) => class extends Parent { field = 1; other = this.given.length; },
  nested: (Parent) => class extends (class extends Parent { inner = 1; }) { outer = 2; },
  rest: (Parent) => class extends Parent { constructor(...rest) { super(...rest); this.seen = rest.length; } },
  spread: (Parent) => class extends Parent { constructor(a, ...rest) { super(a, ...rest); this.target = new.target.name; } },
  explicit: (Parent) => class extends Parent { constructor(a, b, c) { super(a, b, c); this.count = arguments.length; } },
  passed: (Parent) => class extends Parent { constructor() { super(...arguments); this.count = arguments.length; } },
};

const makers = {
  created: (Child) => (a) => new Child(a, 'b', a + 1),
  reflected: (Child) => (a) => Reflect.construct(Child, [a, 'b', a + 1]),
  retargeted: (Child) => { const Other = class extends Child { }; return (a) => Reflect.construct(Child, [a, 'b', a + 1], Other); },
  wrapped: (Child) => { const inner = (...all) => new Child(...all); return (a) => inner(a, 'b', a + 1); },
};

function check(make, count) {
  let wrong = 0;
  for (let i = 0; i < count; i++) {
    const { given } = make(i);
    if (given.length !== 3 || given[0] !== i || given[1] !== 'b' || given[2] !== i + 1) wrong++;
  }
  return wrong;
}

function direct(Child) {
  while (Object.getPrototypeOf(Child).name === '' && Object.hasOwn(Object.getPrototypeOf(Child).prototype, 'constructor') && Object.getPrototypeOf(Object.getPrototypeOf(Child)) !== Function.prototype) Child = Object.getPrototypeOf(Child);
  return Child;
}

const failures = [];
for (const [parentName, parent] of Object.entries(parents)) {
  for (const [childName, child] of Object.entries(children)) {
    for (const [makerName, maker] of Object.entries(makers)) {
      const Parent = parent(), Replacement = parents.plain();
      const Child = child(Parent);
      const run = new Function('check', 'make', 'return function run(count) { return check(make, count); }')(
        new Function(`return ${check}`)(), new Function('Child', `return (${maker})(Child)`)(Child));
      let wrong = 0;
      for (let k = 0; k < 12; k++) wrong += run(500);
      const link = direct(Child);
      for (const next of [Replacement, Parent, Replacement]) {
        Object.setPrototypeOf(link, next);
        for (let k = 0; k < 3; k++) wrong += run(40);
      }
      if (wrong) failures.push(`${parentName}/${childName}/${makerName}: ${wrong}`);
    }
  }
}
assert.deepStrictEqual(failures, []);

class Failing { constructor(n) { if (n !== undefined) throw new TypeError('n' + n); this.quiet = true; } }
class FromBase extends (class { constructor(n) { this.n = n; } }) { field = 1; }
function outcome(n) { try { return new FromBase(n).quiet ? 'quiet' : 'made'; } catch (error) { return error.message; } }
for (let i = 0; i < 20000; i++) assert.strictEqual(outcome(i), 'made');
Object.setPrototypeOf(FromBase, Failing);
for (let i = 0; i < 300; i++) assert.strictEqual(outcome(i), 'n' + i);
console.log('ok');
