export let limit = 3, label = 'x';
let hidden = 1, shared = 1;
export { hidden as renamed, shared, shared as twin, shared as default };
export var loose = 1;
export function declared() { return 1; }
export let made = 1;
export const fixed = 5;
let callback;

eval('made = 2; 0');
export const seenAtTop = made;

export const codes = [
  'limit = 10', 'limit = 11; 0', '{ limit = 12 }', 'limit++', 'limit += 5', '[limit] = [18]', '({ limit } = { limit: 19 })',
  'for (limit of [20]);', '(() => { limit = 21 })()', "eval('limit = 22; 0')", 'var z = 1; limit = 23', 'let q = 1; limit = 24',
  'class K { static { limit = 25; } }', "label = 'y'; limit = 26", 'hidden = 27', 'shared = 28; 0', 'loose = 29; 0', 'declared = () => 30; 0',
  'function declared() { return 31; }', 'let limit = 99; limit = 98', 'var limited = 1; limited = 2', 'callback = (v) => { limit = v; }; 0',
];
export function go(code) { eval(code); return state(); }
export const arrow = (code) => { (() => eval(code))(); return state(); };
export function late(value) { callback(value); return state(); }
export function isolated(code, limit) { eval(code); return limit; }
export async function afterAwait(code) { await null; eval(code); return state(); }
function state() { return [limit, label, hidden, shared, shared, shared, loose, declared()].join(); }
export function denied() { try { eval('fixed = 6; 0'); return 'stored'; } catch (error) { return error.name; } }
