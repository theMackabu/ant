import { a } from './ring-a.mjs';
export const b = 'b';
export function readA(n) { let last; for (let i = 0; i < n; i++) try { last = typeof a; } catch (error) { last = error.name; } return last; }
