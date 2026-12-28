import { Derived } from './barrel.mjs';
export const LEVEL = 3;
export function helper(text) { return `<${text}:${LEVEL}>`; }
export function make() { return new Derived(); }
