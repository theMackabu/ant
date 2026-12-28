export default function fn() { return typeof fn; }
fn.mark = 1;
export { fn as again };
export function swap(value) { fn = value; return fn; }
