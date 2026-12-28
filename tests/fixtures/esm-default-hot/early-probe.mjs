import text from './early.mjs';
export function probe() {
  const seen = {};
  for (let i = 0; i < 3000; i++) {
    let got;
    try { got = text; } catch (error) { got = error.name; }
    seen[got] = (seen[got] ?? 0) + 1;
  }
  return JSON.stringify(seen);
}
