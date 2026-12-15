// @ant: compact_on_build
import { argString, define, defineSpecial, parseFlags } from 'ant:internal/shell/builtins/shared';
import { SCALAR, INDEXED, ASSOCIATIVE } from 'ant:internal/shell/context';
import { ShellError } from 'ant:internal/shell/errors';
import { declareLine } from 'ant:internal/shell/expansion';
import { isName } from 'ant:internal/shell/parser';
import { AssignWord, evaluateArithmetic, setArray, setVar } from 'ant:internal/shell/variables';

function splitAssignText(text) {
  const m = /^([A-Za-z_][A-Za-z0-9_]*)(\[[^\]]*\])?(\+?)=([^]*)$/.exec(text);
  if (!m) return null;
  return { n: m[1], i: m[2] ? m[2].slice(1, -1) : undefined, v: m[4], a: null, p: m[3] === '+' };
}

function printDeclarations(ctx, io, filter) {
  for (const name of ctx.vars.names()) {
    const variable = ctx.vars.find(name);
    if (!variable || !filter(variable)) continue;
    io.out(declareLine(name, variable) + '\n');
  }
}

function applyAttributes(ctx, variable, on, off, name) {
  if (on.has('a') && variable.kind === SCALAR) {
    variable.setIndexed();
  }
  if (on.has('A') && variable.kind !== ASSOCIATIVE) {
    if (variable.kind === INDEXED && variable.elements.length) throw new ShellError(`${name}: cannot convert indexed to associative array`);
    variable.elements = new Map();
    if (variable.kind === SCALAR && variable.value !== undefined) variable.elements.set('0', variable.value);
    variable.value = undefined;
    variable.kind = ASSOCIATIVE;
  }
  if (on.has('i')) variable.integer = true;
  if (off.has('i')) variable.integer = false;
  if (on.has('l')) {
    variable.lowercase = true;
    variable.uppercase = false;
  }
  if (on.has('u')) {
    variable.uppercase = true;
    variable.lowercase = false;
  }
  if (off.has('l')) variable.lowercase = false;
  if (off.has('u')) variable.uppercase = false;
  if (on.has('x')) {
    variable.exported = true;
    ctx.vars.dirty = true;
  }
  if (off.has('x')) {
    if (variable.exported) ctx.vars.dirty = true;
    variable.exported = false;
  }
}

function declare(ctx, argv, io, mode) {
  const allowed = mode === 'export' ? 'fnp' : mode === 'readonly' ? 'aAfp' : 'aAfFgilnprtux';
  const parsed = parseFlags(argv, allowed);
  if (parsed.error) {
    io.error(argString(argv[0]), parsed.error);
    return 2;
  }
  const { on, off, rest } = parsed;
  if (mode === 'export' && !on.has('n')) on.add('x');
  if (mode === 'export' && on.has('n')) {
    on.delete('n');
    on.delete('x');
    off.add('x');
  }
  if (mode === 'readonly') on.add('r');
  if (on.has('f') || on.has('F')) {
    const list = rest.length ? rest.map(argString) : ctx.funcs.names();
    let status = 0;
    for (const name of list) {
      const fn = ctx.funcs.get(name);
      if (!fn) {
        status = 1;
        continue;
      }
      if (on.has('F')) io.out(rest.length ? `${name}\n` : `declare -f ${name}\n`);
      else io.out(`${fn.text}\n`);
    }
    return status;
  }
  const local = mode === 'local' || (mode === 'declare' && ctx.functionStack.length > 0 && !on.has('g'));
  if (mode === 'local' && ctx.functionStack.length === 0) {
    io.error('local', 'can only be used in a function');
    return 1;
  }
  if (rest.length === 0 || on.has('p')) {
    if (rest.length) {
      let status = 0;
      for (const arg of rest) {
        const name = argString(arg);
        const v = ctx.vars.findRaw(name);
        if (!v) {
          io.error(argString(argv[0]), `${name}: not found`);
          status = 1;
          continue;
        }
        io.out(declareLine(name, v) + '\n');
      }
      return status;
    }
    const filter = variable => (!on.has('x') || variable.exported)
      && (!on.has('r') || variable.readonly)
      && (!on.has('a') || variable.kind === INDEXED)
      && (!on.has('A') || variable.kind === ASSOCIATIVE)
      && (!on.has('i') || variable.integer);
    printDeclarations(ctx, io, filter);
    return 0;
  }
  let status = 0;
  for (const arg of rest) {
    if (arg === '-' && local) {
      const frame = ctx.vars.frames[ctx.vars.frames.length - 1];
      if (!frame.savedOpts) frame.savedOpts = Object.assign({}, ctx.opts);
      continue;
    }
    let spec = arg instanceof AssignWord ? arg : splitAssignText(argString(arg));
    const name = spec ? spec.n : argString(arg);
    if (!isName(name)) {
      io.error(argString(argv[0]), `\`${argString(arg)}': not a valid identifier`);
      status = 1;
      continue;
    }
    if (on.has('n') || off.has('n')) {
      let raw = local ? ctx.vars.local(name) : ctx.vars.findRaw(name);
      if (!raw) {
        raw = ctx.vars.frames[0].get(name);
        if (!raw || raw.deleted) {
          ctx.vars.writable(name);
          raw = ctx.vars.findRaw(name);
        }
      }
      if (off.has('n')) {
        raw.nameref = false;
        continue;
      }
      if (spec && spec.v !== undefined && spec.v !== null && spec.v !== '' && !/^[A-Za-z_][A-Za-z0-9_]*(\[.*\])?$/.test(spec.v)) {
        io.error(argString(argv[0]), `\`${spec.v}': invalid variable name for name reference`);
        status = 1;
        continue;
      }
      if (spec && spec.v === name) {
        io.error(argString(argv[0]), `${name}: nameref variable self references not allowed`);
        status = 1;
        continue;
      }
      raw.nameref = true;
      raw.kind = SCALAR;
      if (spec) raw.value = spec.v;
      if (on.has('r')) raw.readonly = true;
      continue;
    }
    let variable;
    if (local) {
      const existing = ctx.vars.find(name);
      variable = ctx.vars.local(name);
      if (!spec && existing && variable !== existing && variable.value === undefined && variable.kind === SCALAR && !on.has('a') && !on.has('A')) {
        if (existing.exported) variable.exported = true;
      }
    } else variable = ctx.vars.writable(name);
    if (variable.readonly && (spec || on.size > 1 || !on.has('r'))) {
      if (spec || !on.has('r')) {
        io.error(argString(argv[0]), `${name}: readonly variable`);
        status = 1;
        continue;
      }
    }
    try {
      applyAttributes(ctx, variable, on, off, name);
      if (spec) {
        if (spec.a) setArray(ctx, name, spec.a, spec.p, variable);
        else setVar(ctx, name, spec.i, spec.v, spec.p, variable);
        if (variable.exported) ctx.vars.dirty = true;
      }
    } catch (error) {
      if (!(error instanceof ShellError)) throw error;
      io.error(argString(argv[0]), error.message);
      status = 1;
      continue;
    }
    if (on.has('r')) variable.readonly = true;
  }
  return status;
}

define('declare typeset', (ctx, argv, io) => declare(ctx, argv, io, 'declare'));
define('local', (ctx, argv, io) => declare(ctx, argv, io, 'local'));
defineSpecial('export', (ctx, argv, io) => declare(ctx, argv, io, 'export'));
defineSpecial('readonly', (ctx, argv, io) => declare(ctx, argv, io, 'readonly'));

defineSpecial('unset', (ctx, argv, io) => {
  const parsed = parseFlags(argv, 'fvn');
  if (parsed.error) {
    io.error('unset', parsed.error);
    return 2;
  }
  let status = 0;
  for (const arg of parsed.rest) {
    const name = argString(arg);
    if (parsed.on.has('f')) {
      ctx.funcs.delete(name);
      continue;
    }
    const m = /^([A-Za-z_][A-Za-z0-9_]*)\[(.*)\]$/.exec(name);
    if (m) {
      const variable = ctx.vars.find(m[1]);
      if (variable && variable.readonly) {
        io.error('unset', `${m[1]}: cannot unset: readonly variable`);
        status = 1;
        continue;
      }
      if (variable) {
        const own = ctx.vars.writable(m[1]);
        if (m[2] === '@' || m[2] === '*') ctx.vars.unset(m[1]);
        else if (own.kind === ASSOCIATIVE) own.elements.delete(m[2]);
        else if (own.kind === INDEXED) {
          let index = evaluateArithmetic(ctx, m[2]);
          if (index < 0) index += own.elements.length;
          delete own.elements[index];
        } else if (evaluateArithmetic(ctx, m[2]) === 0) own.value = undefined;
      }
      continue;
    }
    if (!isName(name)) {
      io.error('unset', `\`${name}': not a valid identifier`);
      status = 1;
      continue;
    }
    const variable = ctx.vars.find(name);
    if (!variable && !parsed.on.has('v') && ctx.funcs.get(name)) {
      ctx.funcs.delete(name);
      continue;
    }
    if (!ctx.vars.unset(name, parsed.on.has('n'))) {
      io.error('unset', `${name}: cannot unset: readonly variable`);
      status = 1;
    }
  }
  return status;
});

define('let', (ctx, argv, io) => {
  if (argv.length < 2) {
    io.error('let', 'expression expected');
    return 1;
  }
  let value = 0;
  for (const arg of argv.slice(1)) value = evaluateArithmetic(ctx, argString(arg));
  return value === 0 ? 1 : 0;
});
