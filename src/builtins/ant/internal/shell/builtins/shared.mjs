// @ant: compact_on_build
import { registry } from 'ant:internal/shell/runtime';

export const builtins = registry.builtins;

export function define(names, run, { stdin = false, special = false } = {}) {
  const builtin = { run, stdin, special };
  for (const name of names.split(' ')) builtins[name] = builtin;
}

export function defineSpecial(names, run, flags) {
  define(names, run, { ...flags, special: true });
}

export function argString(arg) {
  return typeof arg === 'string' ? arg : String(arg);
}

export function parseFlags(argv, allowed) {
  const on = new Set();
  const off = new Set();
  let i = 1;
  for (; i < argv.length; i++) {
    const a = argv[i];
    if (typeof a !== 'string') break;
    if (a === '--') {
      i++;
      break;
    }
    if (!/^[-+][A-Za-z]+$/.test(a)) break;
    for (const flag of a.slice(1)) {
      if (!allowed.includes(flag)) return { error: `${a[0]}${flag}: invalid option` };
      (a[0] === '-' ? on : off).add(flag);
    }
  }
  return { on, off, rest: argv.slice(i) };
}
