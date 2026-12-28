import * as self from './self.mjs';
import { step as own } from './self.mjs';
export let step = 1;
export function walk(n) { let t = 0; for (let i = 0; i < n; i++) { t += own; if (i === n >> 1) step = 5; } return t; }
export const keys = () => Object.keys(self).join();
