// @ant: compact_on_build
import fs from 'node:fs';
import { createRequire } from 'node:module';
import { Sink } from 'ant:internal/shell/bytes';

export const windows = process.platform === 'win32' ? createRequire(import.meta.url)('ant:internal/shell/windows') : null;

export const SCALAR = 0;
export const INDEXED = 1;
export const ASSOCIATIVE = 2;

export class ShellVariable {
  constructor(value) {
    this.value = value;
    this.elements = null;
    this.kind = SCALAR;
    this.exported = false;
    this.readonly = false;
    this.integer = false;
    this.lowercase = false;
    this.uppercase = false;
    this.nameref = false;
    this.deleted = false;
    this.sharedDefault = false;
  }

  setIndexed(elements = this.value === undefined ? [] : [this.value]) {
    this.kind = INDEXED;
    this.elements = elements;
    this.value = undefined;
  }

  clone() {
    const copy = new ShellVariable(this.value);
    copy.elements = this.kind === INDEXED ? this.elements.slice() : this.kind === ASSOCIATIVE ? new Map(this.elements) : null;
    copy.kind = this.kind;
    copy.exported = this.exported;
    copy.readonly = this.readonly;
    copy.integer = this.integer;
    copy.lowercase = this.lowercase;
    copy.uppercase = this.uppercase;
    copy.nameref = this.nameref;
    copy.deleted = this.deleted;
    return copy;
  }

  isSet() {
    if (this.deleted) return false;
    if (this.kind === SCALAR) return this.value !== undefined;
    if (this.kind === INDEXED) return this.elements[0] !== undefined;
    return this.elements.has('0');
  }
}

function sharedVar(value) {
  const variable = new ShellVariable(value);
  variable.sharedDefault = true;
  return variable;
}

const DEFAULT_VARS = new Map([
  ['IFS', sharedVar(' \t\n')],
  ['PS4', sharedVar('+ ')],
  ['OPTIND', sharedVar('1')]
]);

class VariableScope {
  constructor(parent, env = null) {
    this.frames = [new Map()];
    this.parent = parent;
    this.env = parent ? parent.env : env || process.env;
    this.dirty = parent ? parent.dirty : env !== null;
  }

  find(name) {
    let variable = this.findRaw(name);
    for (let depth = 0; variable !== null && variable.nameref && variable.value && depth < 16; depth++) variable = this.findRaw(variable.value);
    return variable;
  }

  findRaw(name) {
    const frames = this.frames;
    for (let i = frames.length - 1; i >= 0; i--) {
      const variable = frames[i].get(name);
      if (variable !== undefined) return variable.deleted ? null : variable;
    }
    if (this.parent) return this.parent.findRaw(name);
    const shared = DEFAULT_VARS.get(name);
    if (shared) return shared;
    const env = this.env[name];
    if (typeof env === 'string') {
      const variable = new ShellVariable(env);
      variable.exported = true;
      frames[0].set(name, variable);
      return variable;
    }
    return null;
  }

  writable(name, depth = 0) {
    const frames = this.frames;
    for (let i = frames.length - 1; i >= 0; i--) {
      const variable = frames[i].get(name);
      if (variable !== undefined) {
        if (variable.deleted) {
          const fresh = new ShellVariable(undefined);
          fresh.exported = variable.exported;
          frames[i].set(name, fresh);
          return fresh;
        }
        if (variable.nameref && variable.value && depth < 16) return this.writable(variable.value, depth + 1);
        return variable;
      }
    }
    const inherited = this.parent ? this.parent.findRaw(name) : this.findRaw(name);
    if (inherited && inherited.nameref && inherited.value && depth < 16) return this.writable(inherited.value, depth + 1);
    if (inherited) {
      if (!this.parent && !inherited.sharedDefault) return inherited;
      const copy = inherited.clone();
      frames[0].set(name, copy);
      return copy;
    }
    const fresh = new ShellVariable(undefined);
    frames[0].set(name, fresh);
    return fresh;
  }

  local(name) {
    const top = this.frames[this.frames.length - 1];
    let variable = top.get(name);
    if (!variable || variable.deleted) {
      variable = new ShellVariable(undefined);
      top.set(name, variable);
    }
    return variable;
  }

  unset(name, raw = false, depth = 0) {
    const frames = this.frames;
    const ref = raw ? null : this.findRaw(name);
    if (ref && ref.nameref && ref.value && depth < 16) return this.unset(ref.value, false, depth + 1);
    for (let i = frames.length - 1; i >= 0; i--) {
      const variable = frames[i].get(name);
      if (variable !== undefined) {
        if (variable.readonly) return false;
        if (variable.exported) this.dirty = true;
        const tomb = new ShellVariable(undefined);
        tomb.deleted = true;
        frames[i].set(name, tomb);
        return true;
      }
    }
    const inherited = this.parent ? this.parent.findRaw(name) : this.findRaw(name);
    if (inherited) {
      if (inherited.readonly) return false;
      if (inherited.exported) this.dirty = true;
      const tomb = new ShellVariable(undefined);
      tomb.deleted = true;
      frames[0].set(name, tomb);
    }
    return true;
  }

  names() {
    const set = new Set();
    let vars = this;
    const chain = [];
    while (vars) {
      chain.push(vars);
      vars = vars.parent;
    }
    for (const name of Object.keys(this.env)) set.add(name);
    for (const v of chain) for (const frame of v.frames) for (const name of frame.keys()) set.add(name);
    return [...set].filter(name => this.find(name)).sort();
  }
}

class FunctionScope {
  constructor(parent) {
    this.map = null;
    this.parent = parent;
  }

  get(name) {
    const f = this.map === null ? undefined : this.map.get(name);
    if (f !== undefined) return f;
    return this.parent ? this.parent.get(name) : null;
  }

  set(name, fn) {
    (this.map ??= new Map()).set(name, fn);
  }

  delete(name) {
    (this.map ??= new Map()).set(name, null);
  }

  names() {
    const set = new Set();
    for (let f = this; f; f = f.parent) if (f.map) for (const name of f.map.keys()) set.add(name);
    return [...set].filter(name => this.get(name)).sort();
  }
}

export const DEFAULT_OPTS = {
  e: false, u: false, x: false, f: false, C: false, a: false, n: false, v: false,
  pipefail: false, nullglob: false, failglob: false, dotglob: false, globstar: false,
  extglob: false, nocaseglob: false, nocasematch: false, lastpipe: false, xpg_echo: false,
  expand_aliases: false, posix: false, inherit_errexit: false, shift_verbose: false,
  checkwinsize: true, cmdhist: true, extquote: true, globasciiranges: true, globskipdots: true,
  complete_fullquote: true, force_fignore: true, hostcomplete: true, progcomp: true,
  interactive_comments: true, patsub_replacement: true, promptvars: true, sourcepath: true
};

export class Root {
  constructor() {
    this.out = new Sink();
    this.err = new Sink();
    this.owned = null;
    this.jobs = null;
    this.jobCounter = 0;
    this.signal = null;
    this.start = Date.now();
    this.arithDepth = 0;
    this.abort = null;
    this.aliases = null;
    this.disabled = null;
    this.funcDepth = 0;
  }
}

let cwdCache = { physical: null, pwd: null, logical: null };

function logicalCwd() {
  const physical = process.cwd();
  const pwd = process.env.PWD;
  if (cwdCache.physical === physical && cwdCache.pwd === pwd) return cwdCache.logical;
  let logical = physical;
  if (pwd && pwd !== physical && pwd.startsWith('/')) {
    try {
      const a = fs.statSync(pwd);
      const b = fs.statSync(physical);
      if (a.dev === b.dev && a.ino === b.ino) logical = pwd;
    } catch {}
  }
  cwdCache = { physical, pwd, logical };
  return logical;
}

function resolveCwd(dir) {
  const base = logicalCwd();
  if (windows) return windows.resolve(base, dir);
  const joined = dir.startsWith('/') ? dir : `${base}/${dir}`;
  const parts = [];
  for (const part of joined.split('/')) {
    if (part === '' || part === '.') continue;
    if (part === '..') parts.pop();
    else parts.push(part);
  }
  return '/' + parts.join('/');
}

export class Ctx {
  static top(options = null) {
    const root = new Root();
    const ctx = new Ctx();
    ctx.root = root;
    const inherit = options?.stdio === 'inherit';
    if (!inherit && options?.print) {
      root.out.mirror = process.stdout;
      root.err.mirror = process.stderr;
    }
    let env = options?.env ?? null;
    if (windows) env = windows.normalizeEnvironment(env ?? process.env);
    else if (env) env = Object.fromEntries(Object.entries(env).filter(([, value]) => value !== undefined).map(([name, value]) => [name, String(value)]));
    ctx.vars = new VariableScope(null, env);
    ctx.funcs = new FunctionScope(null);
    ctx.fds = inherit
      ? [{ kind: 'host', fd: 0 }, { kind: 'host', fd: 1 }, { kind: 'host', fd: 2 }]
      : [{ kind: 'null' }, { kind: 'capture', sink: root.out }, { kind: 'capture', sink: root.err }];
    ctx.fds.length = 10;
    ctx.cwd = options && options.cwd ? resolveCwd(String(options.cwd)) : logicalCwd();
    ctx.positionalArgs = [];
    ctx.arg0 = 'ant';
    ctx.opts = Object.create(DEFAULT_OPTS);
    ctx.status = 0;
    ctx.substitutionStatus = 0;
    ctx.errexitSuppressionDepth = 0;
    ctx.post = null;
    ctx.lineNumber = 0;
    ctx.umask = typeof process.umask === 'function' ? process.umask() : 0o022;
    ctx.functionStack = [];
    ctx.functionLines = null;
    ctx.limits = null;
    ctx.traps = null;
    ctx.level = 0;
    ctx.dirs = null;
    ctx.lastBg = '';
    ctx.job = null;
    ctx.lastArgument = undefined;
    ctx.inTrap = false;
    ctx.aliasing = null;
    if (ctx.vars.env.POSIXLY_CORRECT !== undefined) ctx.opts.posix = true;
    if (ctx.vars.env.PWD !== ctx.cwd) {
      const pwd = new ShellVariable(ctx.cwd);
      pwd.exported = true;
      ctx.vars.frames[0].set('PWD', pwd);
      ctx.vars.dirty = true;
    }
    return ctx;
  }

  subshell() {
    const ctx = new Ctx();
    ctx.root = this.root;
    ctx.vars = new VariableScope(this.vars);
    ctx.funcs = new FunctionScope(this.funcs);
    ctx.fds = this.fds.slice();
    ctx.cwd = this.cwd;
    ctx.positionalArgs = this.positionalArgs;
    ctx.arg0 = this.arg0;
    ctx.opts = Object.assign(Object.create(DEFAULT_OPTS), this.opts);
    ctx.status = this.status;
    ctx.substitutionStatus = 0;
    ctx.errexitSuppressionDepth = this.errexitSuppressionDepth;
    ctx.post = null;
    ctx.lineNumber = this.lineNumber;
    ctx.umask = this.umask;
    ctx.functionStack = this.functionStack.slice();
    ctx.functionLines = this.functionLines ? this.functionLines.slice() : null;
    ctx.limits = this.limits ? new Map(this.limits) : null;
    ctx.traps = null;
    ctx.level = this.level + 1;
    ctx.dirs = this.dirs ? this.dirs.slice() : null;
    ctx.lastBg = this.lastBg;
    ctx.job = this.job;
    ctx.lastArgument = this.lastArgument;
    ctx.inTrap = false;
    ctx.aliasing = null;
    return ctx;
  }
}
