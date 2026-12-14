// @ant: compact_on_build
import { argString, define, defineSpecial, parseFlags } from 'ant:internal/shell/builtins/shared';
import { SCALAR } from 'ant:internal/shell/context';
import { declareLine, shellQuote } from 'ant:internal/shell/expansion';
import { SHOPT_NAMES as SHOPT, get, setVar } from 'ant:internal/shell/variables';

const SHOPT_IGNORED = new Set(['inherit_errexit', 'sourcepath', 'checkwinsize', 'histappend', 'globskipdots', 'patsub_replacement', 'progcomp', 'promptvars', 'interactive_comments', 'cmdhist', 'complete_fullquote', 'extquote', 'force_fignore', 'hostcomplete']);

const SET_OPTIONS = {
  allexport: 'a', errexit: 'e', noglob: 'f', noclobber: 'C', nounset: 'u', xtrace: 'x', noexec: 'n', verbose: 'v', pipefail: 'pipefail', posix: 'posix'
};
const SET_IGNORED = new Set(['braceexpand', 'hashall', 'interactive-comments', 'monitor', 'notify', 'emacs', 'vi', 'ignoreeof', 'physical', 'privileged', 'functrace', 'errtrace', 'history', 'histexpand', 'keyword', 'onecmd']);

function optionsString(ctx) {
  const lines = [];
  const names = ['allexport', 'braceexpand', 'errexit', 'hashall', 'interactive-comments', 'noclobber', 'noexec', 'noglob', 'nounset', 'pipefail', 'posix', 'verbose', 'xtrace'];
  for (const name of names) {
    const key = SET_OPTIONS[name];
    const on = key ? !!ctx.opts[key] : name === 'braceexpand' || name === 'hashall' || name === 'interactive-comments';
    lines.push(`${name.padEnd(15)}\t${on ? 'on' : 'off'}`);
  }
  return lines.join('\n') + '\n';
}

defineSpecial('set', (ctx, argv, io) => {
  if (argv.length === 1) {
    for (const name of ctx.vars.names()) {
      const variable = ctx.vars.find(name);
      if (!variable) continue;
      if (variable.kind === SCALAR) {
        if (variable.value !== undefined) io.out(`${name}=${shellQuote(variable.value).replace(/^'([A-Za-z0-9_@%+=:,./-]*)'$/, '$1')}\n`);
      } else io.out(declareLine(name, variable).replace(/^declare -\S+ /, '') + '\n');
    }
    return 0;
  }
  let i = 1;
  let setPositional = false;
  for (; i < argv.length; i++) {
    const a = argString(argv[i]);
    if (a === '--') {
      i++;
      setPositional = true;
      break;
    }
    if (a === '-') {
      ctx.opts.x = false;
      ctx.opts.v = false;
      i++;
      setPositional = i < argv.length;
      break;
    }
    if (!/^[-+]/.test(a) || a.length < 2) {
      setPositional = true;
      break;
    }
    const enable = a[0] === '-';
    for (let k = 1; k < a.length; k++) {
      const flag = a[k];
      if (flag === 'o') {
        const name = i + 1 < argv.length ? argString(argv[i + 1]) : null;
        if (name === null || /^[-+]/.test(name)) {
          if (enable) io.out(optionsString(ctx));
          else for (const [option, key] of Object.entries(SET_OPTIONS)) io.out(`set ${ctx.opts[key] ? '-' : '+'}o ${option}\n`);
          continue;
        }
        i++;
        if (SET_OPTIONS[name]) {
          ctx.opts[SET_OPTIONS[name]] = enable;
          if (name === 'posix') ctx.opts.expand_aliases = ctx.opts.inherit_errexit = ctx.opts.shift_verbose = enable;
        } else if (!SET_IGNORED.has(name)) {
          io.error('set', `${name}: invalid option name`);
          return 2;
        }
        continue;
      }
      if ('aefuxCnvhBHmbPTEk'.includes(flag)) {
        if ('aefuxCnv'.includes(flag)) ctx.opts[flag] = enable;
        continue;
      }
      io.error('set', `${a[0]}${flag}: invalid option`);
      return 2;
    }
  }
  if (setPositional) ctx.positionalArgs = argv.slice(i).map(argString);
  return 0;
});

define('shift', (ctx, argv, io) => {
  let n = 1;
  if (argv.length > 1) {
    const s = argString(argv[1]);
    if (!/^[0-9]+$/.test(s)) {
      io.error('shift', `${s}: numeric argument required`);
      return 1;
    }
    n = Number(s);
  }
  if (n > ctx.positionalArgs.length) {
    if (ctx.opts.shift_verbose) io.error('shift', `${n}: shift count out of range`);
    return 1;
  }
  ctx.positionalArgs = ctx.positionalArgs.slice(n);
  return 0;
});

define('getopts', (ctx, argv, io) => {
  if (argv.length < 3) {
    io.err('getopts: usage: getopts optstring name [arg ...]\n');
    return 2;
  }
  const spec = argString(argv[1]);
  const name = argString(argv[2]);
  const silent = spec.startsWith(':') || get(ctx, 'OPTERR') === '0';
  const optstring = silent ? spec.slice(1) : spec;
  const args = argv.length > 3 ? argv.slice(3).map(argString) : ctx.positionalArgs;
  let optind = Number(get(ctx, 'OPTIND')) || 1;
  const state = ctx.root.getopts && ctx.root.getopts.optind === optind ? ctx.root.getopts : { optind, offset: 0 };
  const finish = () => {
    setVar(ctx, name, undefined, '?');
    ctx.root.getopts = null;
    return 1;
  };
  if (optind > args.length) return finish();
  const arg = args[optind - 1];
  if (state.offset === 0) {
    if (arg === '--') {
      setVar(ctx, 'OPTIND', undefined, String(optind + 1));
      return finish();
    }
    if (!arg.startsWith('-') || arg === '-') return finish();
    state.offset = 1;
  }
  const ch = arg[state.offset];
  state.offset++;
  const advance = () => {
    if (state.offset >= arg.length) {
      optind++;
      state.offset = 0;
    }
    state.optind = optind;
    setVar(ctx, 'OPTIND', undefined, String(optind));
  };
  const at = optstring.indexOf(ch);
  if (at === -1 || ch === ':') {
    if (silent) {
      setVar(ctx, 'OPTARG', undefined, ch);
    } else {
      io.err(`ant:shell: illegal option -- ${ch}\n`);
      ctx.vars.unset('OPTARG');
    }
    setVar(ctx, name, undefined, '?');
    advance();
    ctx.root.getopts = state;
    return 0;
  }
  if (optstring[at + 1] === ':') {
    let value;
    if (state.offset < arg.length) {
      value = arg.slice(state.offset);
      optind++;
    } else {
      optind++;
      if (optind > args.length) {
        state.offset = 0;
        state.optind = optind;
        setVar(ctx, 'OPTIND', undefined, String(optind));
        if (silent) {
          setVar(ctx, name, undefined, ':');
          setVar(ctx, 'OPTARG', undefined, ch);
        } else {
          io.err(`ant:shell: option requires an argument -- ${ch}\n`);
          setVar(ctx, name, undefined, '?');
          ctx.vars.unset('OPTARG');
        }
        ctx.root.getopts = state;
        return 0;
      }
      value = args[optind - 1];
      optind++;
    }
    state.offset = 0;
    state.optind = optind;
    setVar(ctx, 'OPTIND', undefined, String(optind));
    setVar(ctx, 'OPTARG', undefined, value);
    setVar(ctx, name, undefined, ch);
    ctx.root.getopts = state;
    return 0;
  }
  setVar(ctx, name, undefined, ch);
  ctx.vars.unset('OPTARG');
  advance();
  ctx.root.getopts = state;
  return 0;
});

define('shopt', (ctx, argv, io) => {
  const parsed = parseFlags(argv, 'pqsuo');
  if (parsed.error) {
    io.error('shopt', parsed.error);
    return 2;
  }
  const { on, rest } = parsed;
  const names = rest.map(argString);
  if (on.has('o')) {
    let status = 0;
    for (const name of names) {
      if (!SET_OPTIONS[name]) {
        if (SET_IGNORED.has(name)) continue;
        io.error('shopt', `${name}: invalid option name`);
        status = 1;
        continue;
      }
      if (on.has('s')) ctx.opts[SET_OPTIONS[name]] = true;
      else if (on.has('u')) ctx.opts[SET_OPTIONS[name]] = false;
      else if (!ctx.opts[SET_OPTIONS[name]]) status = 1;
    }
    return status;
  }
  if (!names.length) {
    for (const name of SHOPT) {
      const value = !!ctx.opts[name];
      if (on.has('s') && !value) continue;
      if (on.has('u') && value) continue;
      io.out(on.has('p') ? `shopt ${value ? '-s' : '-u'} ${name}\n` : `${name.padEnd(15)}\t${value ? 'on' : 'off'}\n`);
    }
    return 0;
  }
  let status = 0;
  for (const name of names) {
    if (!SHOPT.includes(name)) {
      if (SHOPT_IGNORED.has(name)) continue;
      io.error('shopt', `${name}: invalid shell option name`);
      status = 1;
      continue;
    }
    if (on.has('s')) ctx.opts[name] = true;
    else if (on.has('u')) ctx.opts[name] = false;
    else {
      const value = !!ctx.opts[name];
      if (!value) status = 1;
      if (!on.has('q')) io.out(on.has('p') ? `shopt ${value ? '-s' : '-u'} ${name}\n` : `${name.padEnd(15)}\t${value ? 'on' : 'off'}\n`);
    }
  }
  return status;
});
