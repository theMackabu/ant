export let n = 0;
export let word = 'first';
export function bump() { n++; }
export function setWord(value) { word = value; }
export function evaluate(source) { return eval(source); }
export class Thing { constructor(v) { this.v = v; } }
export default function main() { return 'main' + n; }
