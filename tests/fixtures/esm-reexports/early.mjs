import { probe } from './early-probe.mjs';
export const result = probe();
export let later = 'l';
export const fixed = 'f';
export class Late {}
export var hoisted = 'v';
export default class {}
export const again = probe();
