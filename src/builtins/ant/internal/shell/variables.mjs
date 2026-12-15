// @ant: compact_on_build
import { createRequire } from 'node:module';
import os from 'node:os';
import { toBytes } from 'ant:internal/shell/bytes';
import { SCALAR, INDEXED, ASSOCIATIVE } from 'ant:internal/shell/context';
import { ArithError, ShellError } from 'ant:internal/shell/errors';

const load = createRequire(import.meta.url);
let arith = null;
let arithmeticTable = null;

function arithLibrary() {
  return (arith ??= load('ant:internal/shell/arith'));
}

export function arithmeticOps() {
  return (arithmeticTable ??= { ...arithLibrary().ops, ...variableAccess });
}

export const AT_INDEX = Symbol('@');
export const STAR_INDEX = Symbol('*');

export class Star {
  constructor(list) {
    this.list = list;
  }
}

export class AssignWord {
  constructor(spec) {
    this.n = spec.n;
    this.i = spec.i;
    this.v = spec.v;
    this.a = spec.a;
    this.p = spec.p;
  }

  toString() {
    if (this.a) return `${this.n}=(${this.a.map(e => e[1]).join(' ')})`;
    return `${this.n}${this.i !== undefined ? `[${this.i}]` : ''}${this.p ? '+' : ''}=${this.v}`;
  }
}

export function ifsOf(ctx) {
  const variable = ctx.vars.find('IFS');
  if (!variable || (variable.kind === SCALAR && variable.value === undefined)) return ' \t\n';
  return variable.kind === SCALAR ? variable.value : String(variable.elements[0] ?? '');
}

export function joinStar(ctx, list) {
  const ifs = ifsOf(ctx);
  return list.join(ifs === '' ? '' : ifs[0]);
}

export function scalarOf(variable) {
  if (variable.kind === SCALAR) return variable.value;
  if (variable.kind === INDEXED) return variable.elements[0];
  return variable.elements.get('0');
}

function bashHash(key) {
  let h = 2166136261;
  const bytes = toBytes(key);
  for (let i = 0; i < bytes.length; i++) {
    h = Math.imul(h, 16777619) >>> 0;
    h = (h ^ bytes[i]) >>> 0;
  }
  return h;
}

export function assocKeys(map) {
  let buckets = 1024;
  while (map.size >= buckets * 2) buckets *= 4;
  const items = [];
  let index = 0;
  for (const key of map.keys()) items.push({ key, bucket: bashHash(key) & (buckets - 1), index: index++ });
  items.sort((a, b) => a.bucket - b.bucket || b.index - a.index);
  return items.map(item => item.key);
}

export function listOf(variable) {
  if (!variable) return [];
  if (variable.kind === SCALAR) return variable.value === undefined ? [] : [variable.value];
  if (variable.kind === INDEXED) {
    const out = [];
    variable.elements.forEach(x => out.push(x));
    return out;
  }
  return assocKeys(variable.elements).map(key => variable.elements.get(key));
}

export function splitRef(name) {
  if (typeof name === 'string' && name.charCodeAt(name.length - 1) === 93) {
    const open = name.indexOf('[');
    if (open > 0) {
      const inner = name.slice(open + 1, -1);
      return [name.slice(0, open), inner === '@' ? AT_INDEX : inner === '*' ? STAR_INDEX : inner];
    }
  }
  return null;
}

function special(ctx, name) {
  switch (name) {
    case '?': return String(ctx.status);
    case '#': return String(ctx.positionalArgs.length);
    case '$': return String(process.pid);
    case '!': return String(ctx.lastBg);
    case '0': return ctx.arg0;
    case '-': {
      let flags = '';
      for (const k of 'aefhnuvxBC') if (k === 'h' || k === 'B' || ctx.opts[k]) flags += k;
      return flags + 'c';
    }
  }
  return undefined;
}

function dynamicVar(ctx, name) {
  switch (name) {
    case 'RANDOM': return String(Math.floor(Math.random() * 32768));
    case 'SECONDS': return String(Math.floor((Date.now() - ctx.root.start) / 1000));
    case 'EPOCHSECONDS': return String(Math.floor(Date.now() / 1000));
    case 'EPOCHREALTIME': return (Date.now() / 1000).toFixed(6);
    case 'LINENO': return String(ctx.lineNumber);
    case '_': return ctx.lastArgument === undefined ? '' : String(ctx.lastArgument);
    case 'BASH_COMMAND': return ctx.command ?? '';
    case 'BASHPID': return String(process.pid);
    case 'BASH_SUBSHELL': return String(ctx.level);
    case 'PPID': return String(process.ppid ?? '');
    case 'UID': case 'EUID': return typeof process.getuid === 'function' ? String(process.getuid()) : '0';
    case 'HOSTNAME': return os.hostname();
    case 'OSTYPE': return process.platform === 'darwin' ? 'darwin' : process.platform === 'linux' ? 'linux-gnu' : process.platform;
    case 'BASH_VERSION': return BASH_VERSION;
    case 'SHELLOPTS': return shellopts(ctx);
    case 'BASHOPTS': return bashopts(ctx);
  }
  return undefined;
}

const DYNAMIC = new Set(['_', 'BASH_COMMAND', 'BASH_VERSION', 'BASH_VERSINFO', 'SHELLOPTS', 'BASHOPTS', 'BASH_LINENO', 'RANDOM', 'SECONDS', 'EPOCHSECONDS', 'EPOCHREALTIME', 'LINENO', 'BASHPID', 'BASH_SUBSHELL', 'PPID', 'UID', 'EUID', 'HOSTNAME', 'OSTYPE', 'FUNCNAME']);

const BASH_VERSINFO = ['5', '2', '0', '1', 'release', process.platform];
const BASH_VERSION = '5.2.0(1)-release';

export function dynamicList(ctx, name) {
  switch (name) {
    case 'FUNCNAME': return ctx.functionStack.slice().reverse();
    case 'BASH_LINENO': return (ctx.functionLines ?? []).slice().reverse().map(String);
    case 'BASH_VERSINFO': return BASH_VERSINFO.slice();
  }
  return null;
}

function shellopts(ctx) {
  const names = { allexport: 'a', braceexpand: null, errexit: 'e', hashall: null, 'interactive-comments': null, noclobber: 'C', noexec: 'n', noglob: 'f', nounset: 'u', pipefail: 'pipefail', posix: 'posix', verbose: 'v', xtrace: 'x' };
  return Object.entries(names).filter(([, key]) => key === null || ctx.opts[key]).map(([name]) => name).join(':');
}

export const SHOPT_NAMES = [
  'checkwinsize', 'cmdhist', 'complete_fullquote', 'dotglob', 'expand_aliases', 'extglob', 'extquote', 'failglob',
  'force_fignore', 'globasciiranges', 'globskipdots', 'globstar', 'hostcomplete', 'inherit_errexit', 'interactive_comments',
  'lastpipe', 'nocaseglob', 'nocasematch', 'nullglob', 'patsub_replacement', 'progcomp', 'promptvars', 'shift_verbose',
  'sourcepath', 'xpg_echo'
];

function bashopts(ctx) {
  const names = SHOPT_NAMES;
  return names.filter(name => ctx.opts[name]).join(':');
}

function unbound(ctx, name) {
  throw new ShellError(`${name}: unbound variable`, 1, true);
}

function arrayIndex(ctx, elements, idx) {
  const index = evaluateArithmetic(ctx, idx);
  return index < 0 ? elements.length + index : index;
}

export function get(ctx, name, idx) {
  if (typeof name !== 'string') {
    if (name instanceof Literal) return name.value;
    name = String(name);
  }
  if (name === '_') return ctx.lastArgument === undefined ? ctx.vars.env._ ?? '' : String(ctx.lastArgument);
  if (idx === undefined) {
    const ref = splitRef(name);
    if (ref) [name, idx] = ref;
  }
  const code = name.charCodeAt(0);
  if (!(code >= 65 && code <= 90) && !(code >= 97 && code <= 122) && code !== 95) {
    if (name === '@') return ctx.positionalArgs.slice();
    if (name === '*') return new Star(ctx.positionalArgs.slice());
    if (code >= 48 && code <= 57) {
      if (name === '0') return ctx.arg0;
      const value = ctx.positionalArgs[Number(name) - 1];
      if (value === undefined) {
        if (ctx.opts.u) unbound(ctx, name);
        return '';
      }
      return value;
    }
    const s = special(ctx, name);
    return s === undefined ? '' : s;
  }
  const variable = ctx.vars.find(name);
  if (idx === AT_INDEX || idx === STAR_INDEX) {
    if (!variable) {
      const list = dynamicList(ctx, name);
      if (list) return idx === AT_INDEX ? list : new Star(list);
    }
    const list = listOf(variable);
    return idx === AT_INDEX ? list : new Star(list);
  }
  if (!variable) {
    if (DYNAMIC.has(name)) {
      const list = dynamicList(ctx, name);
      if (list) return list[idx === undefined ? 0 : evaluateArithmetic(ctx, idx)] ?? '';
      return dynamicVar(ctx, name);
    }
    if (ctx.opts.u) unbound(ctx, name);
    return '';
  }
  let value;
  if (idx === undefined) value = scalarOf(variable);
  else if (variable.kind === ASSOCIATIVE) value = variable.elements.get(idx);
  else if (variable.kind === INDEXED) value = variable.elements[arrayIndex(ctx, variable.elements, idx)];
  else {
    const i = evaluateArithmetic(ctx, idx);
    value = i === 0 || i === -1 ? variable.value : undefined;
  }
  if (value === undefined) {
    if (ctx.opts.u) unbound(ctx, idx === undefined ? name : `${name}[${idx}]`);
    return '';
  }
  return value;
}

export function isset(ctx, name, idx, colon) {
  if (typeof name !== 'string') {
    if (name instanceof Literal) return !colon || name.value !== '';
    name = String(name);
  }
  if (idx === undefined) {
    const ref = splitRef(name);
    if (ref) [name, idx] = ref;
  }
  const code = name.charCodeAt(0);
  if (!(code >= 65 && code <= 90) && !(code >= 97 && code <= 122) && code !== 95) {
    if (name === '@' || name === '*') return colon ? ctx.positionalArgs.length > 0 && ctx.positionalArgs.join('') !== '' : ctx.positionalArgs.length > 0;
    let value;
    if (code >= 48 && code <= 57) value = name === '0' ? ctx.arg0 : ctx.positionalArgs[Number(name) - 1];
    else value = special(ctx, name);
    return value !== undefined && (!colon || value !== '');
  }
  const variable = ctx.vars.find(name);
  if (!variable) {
    if (DYNAMIC.has(name)) return true;
    return false;
  }
  if (idx === AT_INDEX || idx === STAR_INDEX) {
    const list = listOf(variable);
    return colon ? list.length > 0 && list.join('') !== '' : list.length > 0;
  }
  let value;
  if (idx === undefined) value = scalarOf(variable);
  else if (variable.kind === ASSOCIATIVE) value = variable.elements.get(idx);
  else if (variable.kind === INDEXED) value = variable.elements[arrayIndex(ctx, variable.elements, idx)];
  else value = evaluateArithmetic(ctx, idx) === 0 ? variable.value : undefined;
  return value !== undefined && (!colon || value !== '');
}

function applyCase(variable, value) {
  if (variable.lowercase) return value.toLowerCase();
  if (variable.uppercase) return value.toUpperCase();
  return value;
}

export function setVar(ctx, name, idx, value, append = false, target = null) {
  if (idx === undefined) {
    const ref = splitRef(name);
    if (ref) [name, idx] = ref;
  }
  const variable = target || ctx.vars.writable(name);
  if (variable.readonly) throw new ShellError(`${name}: readonly variable`);
  if (variable.integer) {
    let n = evaluateArithmetic(ctx, value);
    if (append) n = arithLibrary().ops.add(evaluateArithmetic(ctx, scalarOf(variable) ?? '0'), n);
    value = String(n);
    append = false;
  }
  value = applyCase(variable, value);
  if (idx === undefined || idx === null) {
    if (variable.kind === SCALAR) variable.value = append ? (variable.value ?? '') + value : value;
    else if (variable.kind === INDEXED) variable.elements[0] = append ? (variable.elements[0] ?? '') + value : value;
    else variable.elements.set('0', append ? (variable.elements.get('0') ?? '') + value : value);
  } else {
    if (variable.kind === SCALAR) {
      variable.setIndexed();
    }
    if (variable.kind === ASSOCIATIVE) variable.elements.set(idx, append ? (variable.elements.get(idx) ?? '') + value : value);
    else {
      const i = arrayIndex(ctx, variable.elements, idx);
      if (i < 0) throw new ShellError(`${name}[${idx}]: bad array subscript`);
      variable.elements[i] = append ? (variable.elements[i] ?? '') + value : value;
    }
  }
  if (variable.exported || ctx.opts.a) {
    variable.exported = true;
    ctx.vars.dirty = true;
  }
  return value;
}

export function setArray(ctx, name, elements, append, target = null) {
  const variable = target || ctx.vars.writable(name);
  if (variable.readonly) throw new ShellError(`${name}: readonly variable`);
  if (variable.kind !== ASSOCIATIVE) {
    let list = [];
    if (append && variable.kind === INDEXED) list = variable.elements;
    else if (append && variable.value !== undefined) list.push(variable.value);
    let next = list.length;
    for (const [key, value, keyAppend] of elements) {
      if (key !== null) {
        next = arrayIndex(ctx, list, key);
        list[next] = keyAppend ? (list[next] ?? '') + applyCase(variable, value) : applyCase(variable, value);
      } else list[next] = applyCase(variable, variable.integer ? String(evaluateArithmetic(ctx, value)) : value);
      next++;
    }
    variable.setIndexed(list);
  } else {
    const map = append ? variable.elements : new Map();
    for (const [key, value, keyAppend] of elements) {
      if (key === null) throw new ShellError(`${name}: ${value}: must use subscript when assigning associative array`);
      map.set(key, keyAppend ? (map.get(key) ?? '') + value : applyCase(variable, value));
    }
    variable.elements = map;
  }
  if (ctx.opts.a) variable.exported = true;
  return variable;
}

export function assignSpec(ctx, spec, target = null) {
  if (spec.a) setArray(ctx, spec.n, spec.a, spec.p, target);
  else setVar(ctx, spec.n, spec.i, spec.v, spec.p, target);
}

export function evaluateArithmetic(ctx, text) {
  if (typeof text === 'number') return text;
  const s = String(text).trim();
  if (s === '') return 0;
  if (/^-?(?:0|[1-9][0-9]{0,14})$/.test(s)) return Number(s);
  try {
    return arithLibrary().evalArith(arithmeticOps(), ctx, parseCached(s));
  } catch (error) {
    if (error instanceof ArithError) throw new ShellError(`${s}: ${error.message}${error.token ? ` (error token is "${error.token}")` : ''}`);
    throw error;
  }
}

const parseCache = new Map();

function parseCached(text) {
  let ast = parseCache.get(text);
  if (!ast) {
    ast = arithLibrary().parseArith(text);
    if (parseCache.size > 1024) parseCache.clear();
    parseCache.set(text, ast);
  }
  return ast;
}

function arithVar(ctx, value, name) {
  if (value === undefined || value === '') return 0;
  if (/^-?(?:0|[1-9][0-9]{0,14})$/.test(value)) return Number(value);
  const s = value.trim();
  if (/^(?:[0-9]+|0[xX][0-9a-fA-F]+|[0-9]+#[0-9A-Za-z@_]+)$/.test(s)) {
    try {
      return arithLibrary().parseNumber(s);
    } catch (error) {
      if (error instanceof ArithError) throw new ShellError(`${s}: ${error.message} (error token is "${s}")`);
      throw error;
    }
  }
  const root = ctx.root;
  if (++root.arithDepth > 1024) {
    root.arithDepth = 0;
    throw new ShellError(`${name}: expression recursion level exceeded`);
  }
  try {
    return evaluateArithmetic(ctx, s);
  } finally {
    root.arithDepth--;
  }
}

const variableAccess = {
  readVariable(ctx, name) {
    const variable = ctx.vars.find(name);
    if (!variable) {
      if (DYNAMIC.has(name)) return arithVar(ctx, dynamicVar(ctx, name), name);
      if (ctx.opts.u) unbound(ctx, name);
      return 0;
    }
    return arithVar(ctx, scalarOf(variable), name);
  },
  readElement(ctx, name, idx) {
    const variable = ctx.vars.find(name);
    if (!variable) {
      if (ctx.opts.u) unbound(ctx, name);
      return 0;
    }
    let value;
    if (variable.kind === ASSOCIATIVE) value = variable.elements.get(String(idx));
    else if (variable.kind === INDEXED) value = variable.elements[idx < 0 ? variable.elements.length + idx : idx];
    else if (idx === 0) value = variable.value;
    return arithVar(ctx, value, name);
  },
  writeVariable(ctx, name, value) {
    setVar(ctx, name, undefined, String(value));
    return value;
  },
  writeElement(ctx, name, idx, value) {
    setVar(ctx, name, String(idx), String(value));
    return value;
  },
  isAssociative(ctx, name) {
    const variable = ctx.vars.find(name);
    return variable !== null && variable.kind === ASSOCIATIVE;
  },
  readKey(ctx, name, key) {
    const variable = ctx.vars.find(name);
    return arithVar(ctx, variable.elements.get(key), name);
  },
  writeKey(ctx, name, key, value) {
    setVar(ctx, name, key, String(value));
    return value;
  },
  incrementKey(ctx, name, key, delta, post) {
    const old = variableAccess.readKey(ctx, name, key);
    const value = arithLibrary().ops.add(old, delta);
    setVar(ctx, name, key, String(value));
    return post ? old : value;
  },
  invalidOperand(key) {
    throw new ShellError(`${key}: syntax error: operand expected`);
  },
  incrementVariable(ctx, name, delta, post) {
    const old = variableAccess.readVariable(ctx, name);
    const value = arithLibrary().ops.add(old, delta);
    setVar(ctx, name, undefined, String(value));
    return post ? old : value;
  },
  incrementElement(ctx, name, idx, delta, post) {
    const old = variableAccess.readElement(ctx, name, idx);
    const value = arithLibrary().ops.add(old, delta);
    variableAccess.writeElement(ctx, name, idx, value);
    return post ? old : value;
  }
};

export function throwArithmeticError(ctx, text, message, token) {
  throw new ShellError(`${text}: ${message}${token ? ` (error token is "${token}")` : ''}`);
}

export class Literal {
  constructor(value) {
    this.value = value;
  }

  toString() {
    return this.value;
  }
}
