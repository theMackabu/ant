import { b, readA } from './ring-b.mjs';
export const early = readA(300);
export let a = 'a';
export const seen = b;
export function rename(value) { a = value; }
