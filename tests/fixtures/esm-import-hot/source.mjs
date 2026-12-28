export let count = 1;
export let later;
export let lateObject;
export const fixed = 40;
export function call(x) { return x + count; }
export let swap = (x) => x + 1;
export class Box { constructor(v) { this.v = v; } get twice() { return this.v * 2; } }
export let many = 1, zebra = 2, apple = 3, mango = 4;
export function set(name, value) {
  switch (name) {
    case 'count': count = value; break;
    case 'later': later = value; break;
    case 'lateObject': lateObject = value; break;
    case 'swap': swap = value; break;
    case 'many': many = value; break;
  }
}
export function evaluate(source) { return eval(source); }
export default function main(x) { return x * 2; }
