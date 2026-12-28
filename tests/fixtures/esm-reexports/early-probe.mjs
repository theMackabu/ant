import Anonymous, { later, fixed, Late, hoisted } from './early.mjs';
import * as index from './early-index.mjs';
import { later as viaIndex, Anonymous as named } from './early-index.mjs';
const attempt = (read) => { try { return typeof read(); } catch (error) { return error.name; } };
export function probe() {
  return [() => later, () => fixed, () => Late, () => hoisted, () => Anonymous, () => viaIndex, () => named].map(attempt).join();
}
