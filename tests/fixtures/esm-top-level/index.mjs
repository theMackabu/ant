export { count, add, default as double } from './lib.mjs';
export * from './lib.mjs';
let warm = 0;
for (let i = 0; i < 4000; i++) warm = (warm + i * 3) % 1009;
export { warm };
