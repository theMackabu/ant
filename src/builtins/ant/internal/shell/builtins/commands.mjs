// @ant: compact_on_build
import fs from 'node:fs';
import os from 'node:os';
import { RESERVED_WORDS } from 'ant:internal/shell/builtins';
import { argString, builtins, define, parseFlags } from 'ant:internal/shell/builtins/shared';
import { shellQuote } from 'ant:internal/shell/expansion';
import { matchPattern } from 'ant:internal/shell/pattern';
import { resolvePath } from 'ant:internal/shell/fds';
import { clearWhich, enabledBuiltin, executable, which } from 'ant:internal/shell/command';
import { runCommandOnly } from 'ant:internal/shell/runtime';
import { SHOPT_NAMES, get, isset } from 'ant:internal/shell/variables';

function describe(ctx, name) {
  if (RESERVED_WORDS.has(name)) return { kind: 'keyword', text: `${name} is a shell keyword` };
  const fn = ctx.funcs.get(name);
  if (fn) return { kind: 'function', text: `${name} is a function\n${fn.text}` };
  if (enabledBuiltin(ctx, name)) return { kind: 'builtin', text: `${name} is a shell builtin` };
  const path = which(ctx, name);
  if (path && (!name.includes('/') || executable(path))) return { kind: 'file', text: `${name} is ${path}`, path };
  return null;
}

define('type', (ctx, argv, io) => {
  const parsed = parseFlags(argv, 'afptP', false);
  if (parsed.error) {
    io.error('type', parsed.error);
    io.err('type: usage: type [-afptP] name [name ...]\n');
    return 2;
  }
  let status = 0;
  for (const arg of parsed.rest) {
    const name = argString(arg);
    const d = parsed.on.has('P') ? (which(ctx, name) ? { kind: 'file', path: which(ctx, name) } : null) : describe(ctx, name);
    if (!d) {
      if (!parsed.on.has('t') && !parsed.on.has('p') && !parsed.on.has('P')) io.error('type', `${name}: not found`);
      status = 1;
      continue;
    }
    if (parsed.on.has('t')) io.out(d.kind + '\n');
    else if (parsed.on.has('p') || parsed.on.has('P')) {
      if (d.kind === 'file') io.out(d.path + '\n');
    } else io.out(d.text + '\n');
  }
  return status;
});

define('command', async (ctx, argv, io) => {
  let i = 1;
  let verbose = '';
  for (; i < argv.length; i++) {
    const a = argString(argv[i]);
    if (a === '--') {
      i++;
      break;
    }
    if (a === '-' || a[0] !== '-') break;
    const invalid = /[^pvV]/.exec(a.slice(1));
    if (invalid) {
      io.error('command', `-${invalid[0]}: invalid option`);
      io.err('command: usage: command [-pVv] command [arg ...]\n');
      return 2;
    }
    if (a.includes('v')) verbose = 'v';
    if (a.includes('V')) verbose = 'V';
  }
  if (i >= argv.length) return 0;
  if (verbose) {
    let status = 0;
    for (const arg of argv.slice(i)) {
      const name = argString(arg);
      const d = describe(ctx, name);
      if (!d) {
        if (verbose === 'V') io.error('command', `${name}: not found`);
        status = 1;
        continue;
      }
      if (verbose === 'V') io.out(d.text + '\n');
      else io.out((d.kind === 'file' ? d.path : name) + '\n');
    }
    return status;
  }
  await io.flush();
  return runCommandOnly(ctx, argv.slice(i), null, null, true);
}, { stdin: true });

define('builtin', async (ctx, argv, io) => {
  if (argv.length < 2) return 0;
  const name = argString(argv[1]);
  const builtin = enabledBuiltin(ctx, name);
  if (!builtin) {
    io.error('builtin', `${name}: not a shell builtin`);
    return 1;
  }
  return builtin.run(ctx, argv.slice(1), io);
}, { stdin: true });

define('hash', (ctx, argv, io) => {
  const args = argv.slice(1).map(argString);
  if (args.includes('-r')) {
    clearWhich();
    return 0;
  }
  let status = 0;
  for (const name of args) {
    if (name.startsWith('-')) continue;
    if (!which(ctx, name)) {
      io.error('hash', `${name}: not found`);
      status = 1;
    }
  }
  return status;
});

define('alias', (ctx, argv, io) => {
  const aliases = (ctx.root.aliases ??= new Map());
  const args = argv.slice(1).map(argString).filter(a => a !== '-p');
  if (!args.length) {
    for (const [name, value] of [...aliases].sort()) io.out(`${ctx.opts.posix ? '' : 'alias '}${name}=${shellQuote(value)}\n`);
    return 0;
  }
  let status = 0;
  for (const arg of args) {
    const eq = arg.indexOf('=');
    if (eq > 0) {
      aliases.set(arg.slice(0, eq), arg.slice(eq + 1));
      continue;
    }
    if (aliases.has(arg)) io.out(`${ctx.opts.posix ? '' : 'alias '}${arg}=${shellQuote(aliases.get(arg))}\n`);
    else {
      io.error('alias', `${arg}: not found`);
      status = 1;
    }
  }
  return status;
});

define('unalias', (ctx, argv, io) => {
  const aliases = ctx.root.aliases;
  const args = argv.slice(1).map(argString);
  if (args[0] === '-a') {
    if (aliases) aliases.clear();
    return 0;
  }
  let status = 0;
  for (const name of args) {
    if (!aliases || !aliases.delete(name)) {
      io.error('unalias', `${name}: not found`);
      status = 1;
    }
  }
  return status;
});

const KEYWORD_LIST = ['!', 'case', 'coproc', 'do', 'done', 'elif', 'else', 'esac', 'fi', 'for', 'function', 'if', 'in', 'select', 'then', 'time', 'until', 'while', '{', '}', '[[', ']]'];

function commandNames(ctx) {
  const names = new Set([...Object.keys(builtins), ...ctx.funcs.names(), ...KEYWORD_LIST, ...(ctx.root.aliases ? ctx.root.aliases.keys() : [])]);
  for (const dir of get(ctx, 'PATH').split(process.platform === 'win32' ? ';' : ':')) {
    try {
      for (const name of fs.readdirSync(dir || '.')) names.add(name);
    } catch {}
  }
  return [...names];
}

define('compgen', (ctx, argv, io) => {
  const args = argv.slice(1).map(argString);
  const sources = [];
  let words = null;
  let prefix = '';
  let filter = null;
  let suffix = '';
  let pre = '';
  for (let i = 0; i < args.length; i++) {
    const a = args[i];
    if (a === '--') {
      prefix = args[i + 1] ?? '';
      break;
    }
    if (!a.startsWith('-')) {
      prefix = a;
      break;
    }
    for (let k = 1; k < a.length; k++) {
      const flag = a[k];
      const value = () => (k + 1 < a.length ? a.slice(k + 1) : args[++i] ?? '');
      switch (flag) {
        case 'W': words = value(); k = a.length; break;
        case 'A': sources.push({ action: 'alias', alias: 'a', builtin: 'b', command: 'c', directory: 'd', export: 'e', file: 'f', function: 'F', keyword: 'k', user: 'u', variable: 'v', arrayvar: 'arr', enabled: 'b', setopt: 'o', shopt: 's' }[value()]); k = a.length; break;
        case 'X': filter = value(); k = a.length; break;
        case 'S': suffix = value(); k = a.length; break;
        case 'P': pre = value(); k = a.length; break;
        case 'G': sources.push({ glob: value() }); k = a.length; break;
        default: sources.push(flag);
      }
    }
  }
  let out = [];
  for (const source of sources) {
    const key = typeof source === 'object' ? source.action ?? null : source;
    if (typeof source === 'object' && source.glob) {
      try {
        for (const name of fs.readdirSync(ctx.cwd)) if (matchPattern(name, source.glob)) out.push(name);
      } catch {}
      continue;
    }
    switch (key) {
      case 'a': if (ctx.root.aliases) out.push(...ctx.root.aliases.keys()); break;
      case 'b': out.push(...Object.keys(builtins)); break;
      case 'k': out.push(...KEYWORD_LIST); break;
      case 'F': out.push(...ctx.funcs.names()); break;
      case 'v': out.push(...ctx.vars.names()); break;
      case 'arr': out.push(...ctx.vars.names().filter(n => ctx.vars.find(n)?.kind)); break;
      case 'e': out.push(...ctx.vars.names().filter(n => ctx.vars.find(n)?.exported)); break;
      case 'c': out.push(...commandNames(ctx)); break;
      case 'u': {
        try {
          out.push(os.userInfo().username);
        } catch {}
        break;
      }
      case 'o': out.push('allexport', 'errexit', 'noclobber', 'noglob', 'nounset', 'pipefail', 'posix', 'verbose', 'xtrace'); break;
      case 's': out.push(...SHOPT_NAMES); break;
      case 'f':
      case 'd': {
        const slash = prefix.lastIndexOf('/');
        const dir = slash >= 0 ? prefix.slice(0, slash + 1) : '';
        try {
          for (const name of fs.readdirSync(resolvePath(ctx, dir || '.'))) {
            const full = dir + name;
            if (key === 'd') {
              try {
                if (!fs.statSync(resolvePath(ctx, full)).isDirectory()) continue;
              } catch {
                continue;
              }
            }
            out.push(full);
          }
        } catch {}
        break;
      }
    }
  }
  if (words !== null) {
    const ifs = isset(ctx, 'IFS', undefined, false) ? get(ctx, 'IFS') : ' \t\n';
    out.push(...words.split(new RegExp(`[${ifs.replace(/[\]\\^-]/g, '\\$&')}]+`)).filter(Boolean));
  }
  out = out.filter(name => name.startsWith(prefix));
  if (filter !== null) {
    const negate = filter.startsWith('!');
    const pattern = negate ? filter.slice(1) : filter;
    out = out.filter(name => matchPattern(name, pattern) === negate);
  }
  const unique = [...new Set(out)].sort();
  for (const name of unique) io.out(`${pre}${name}${suffix}\n`);
  return unique.length ? 0 : 1;
});

define('complete compopt', () => 0);
define('bind', () => 0);

define('enable', (ctx, argv, io) => {
  const args = argv.slice(1).map(argString);
  const disable = args.includes('-n');
  const names = args.filter(a => !a.startsWith('-'));
  const disabled = (ctx.root.disabled ??= new Set());
  if (!names.length) {
    for (const name of Object.keys(builtins).sort()) {
      const off = disabled.has(name);
      if (disable ? off : !off || args.includes('-a')) io.out(`enable ${off ? '-n ' : ''}${name}\n`);
    }
    return 0;
  }
  let status = 0;
  for (const name of names) {
    if (!builtins[name]) {
      io.error('enable', `${name}: not a shell builtin`);
      status = 1;
      continue;
    }
    if (disable) disabled.add(name);
    else disabled.delete(name);
  }
  return status;
});

define('help', (ctx, argv, io) => {
  const topics = argv.slice(1).map(argString).filter(a => !a.startsWith('-'));
  if (!topics.length) {
    io.out('ant:shell, a bash-compatible shell for Ant.\nThese shell commands are defined internally:\n\n');
    io.out(Object.keys(builtins).sort().join(' ') + '\n');
    return 0;
  }
  let status = 0;
  for (const topic of topics) {
    if (builtins[topic] || KEYWORD_LIST.includes(topic)) io.out(`${topic}: shell ${builtins[topic] ? 'builtin' : 'keyword'}\n`);
    else {
      io.error('help', `no help topics match \`${topic}'.`);
      status = 1;
    }
  }
  return status;
});

define('history', () => 0);

define('fc', (ctx, argv, io) => {
  io.error('fc', 'history specification out of range');
  return 1;
});
