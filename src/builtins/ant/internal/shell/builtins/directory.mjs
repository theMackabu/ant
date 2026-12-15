// @ant: compact_on_build
import fs from 'node:fs';
import os from 'node:os';
import { argString, define } from 'ant:internal/shell/builtins/shared';
import { windows } from 'ant:internal/shell/context';
import { resolvePath } from 'ant:internal/shell/fds';
import { get, isset, setVar } from 'ant:internal/shell/variables';

function normalizeLogical(path) {
  const absolute = path.startsWith('/');
  const parts = [];
  for (const part of path.split('/')) {
    if (part === '' || part === '.') continue;
    if (part === '..') {
      parts.pop();
      continue;
    }
    parts.push(part);
  }
  return (absolute ? '/' : '') + parts.join('/') || '/';
}

function exportedUpdate(ctx, name, value) {
  const variable = ctx.vars.find(name);
  setVar(ctx, name, undefined, value);
  if (variable && variable.exported) ctx.vars.dirty = true;
}

function changeDirectory(ctx, io, target, physical, print) {
  let path;
  if (windows ? windows.isAbsolute(target) : target.startsWith('/')) path = resolvePath(ctx, target);
  else {
    if (!/^\.\.?(\/|$)/.test(target)) {
      const cdpath = isset(ctx, 'CDPATH', undefined, true) ? get(ctx, 'CDPATH') : '';
      for (const dir of cdpath.split(windows ? ';' : ':')) {
        if (!dir) continue;
        const candidate = resolvePath(ctx, dir.endsWith('/') ? dir + target : dir + '/' + target);
        try {
          if (fs.statSync(candidate).isDirectory()) {
            path = candidate;
            print = true;
            break;
          }
        } catch {}
      }
    }
    if (!path) path = resolvePath(ctx, target);
  }
  if (!windows && !physical) path = normalizeLogical(path);
  let st;
  try {
    st = fs.statSync(path);
  } catch (error) {
    io.error('cd', `${target}: ${error.code === 'ENOTDIR' ? 'Not a directory' : error.code === 'EACCES' ? 'Permission denied' : 'No such file or directory'}`);
    return 1;
  }
  if (!st.isDirectory()) {
    io.error('cd', `${target}: Not a directory`);
    return 1;
  }
  if (physical) {
    try {
      path = fs.realpathSync(path);
    } catch {}
  }
  const old = ctx.cwd;
  ctx.cwd = path;
  exportedUpdate(ctx, 'OLDPWD', old);
  exportedUpdate(ctx, 'PWD', path);
  if (print) io.out(path + '\n');
  return 0;
}

define('cd', (ctx, argv, io) => {
  let physical = false;
  let i = 1;
  for (; i < argv.length; i++) {
    const a = argString(argv[i]);
    if (a === '--') {
      i++;
      break;
    }
    if (a === '-' || a[0] !== '-') break;
    const invalid = /[^LPe@]/.exec(a.slice(1));
    if (invalid) {
      io.error('cd', `-${invalid[0]}: invalid option`);
      io.err('cd: usage: cd [-L|[-P [-e]]] [-@] [dir]\n');
      return 2;
    }
    if (a.includes('P')) physical = true;
    if (a.includes('L')) physical = false;
  }
  if (argv.length - i > 1) {
    io.error('cd', 'too many arguments');
    return 2;
  }
  let target = i < argv.length ? argString(argv[i]) : null;
  let print = false;
  if (target === '') {
    io.error('cd', 'null directory');
    return 1;
  }
  if (target === null) {
    if (!isset(ctx, 'HOME', undefined, false)) {
      const home = process.platform === 'win32' ? os.homedir() : null;
      if (!home) {
        io.error('cd', 'HOME not set');
        return 1;
      }
      target = home;
    } else target = get(ctx, 'HOME');
    if (target === '') return 0;
  } else if (target === '-') {
    if (!isset(ctx, 'OLDPWD', undefined, true)) {
      io.error('cd', 'OLDPWD not set');
      return 1;
    }
    target = get(ctx, 'OLDPWD');
    print = true;
  }
  return changeDirectory(ctx, io, target, physical, print);
});

define('pwd', (ctx, argv, io) => {
  let physical = false;
  for (let i = 1; i < argv.length; i++) {
    const a = argString(argv[i]);
    if (a === '--' || a === '-' || a[0] !== '-') break;
    const invalid = /[^LP]/.exec(a.slice(1));
    if (invalid) {
      io.error('pwd', `-${invalid[0]}: invalid option`);
      io.err('pwd: usage: pwd [-LP]\n');
      return 2;
    }
    physical = a.lastIndexOf('P') > a.lastIndexOf('L');
  }
  let path = ctx.cwd;
  if (physical) {
    try {
      path = fs.realpathSync(path);
    } catch {}
  }
  io.out(path + '\n');
  return 0;
});

function homeAbbrev(ctx, path) {
  const home = isset(ctx, 'HOME', undefined, true) ? get(ctx, 'HOME') : '';
  if (home && (path === home || path.startsWith(home + '/'))) return '~' + path.slice(home.length);
  return path;
}

function printDirs(ctx, io, long) {
  const list = [ctx.cwd, ...(ctx.dirs ?? [])].map(p => (long ? p : homeAbbrev(ctx, p)));
  io.out(list.join(' ') + '\n');
}

define('dirs', (ctx, argv, io) => {
  const args = argv.slice(1).map(argString);
  if (args.includes('-c')) {
    ctx.dirs = [];
    return 0;
  }
  if (args.includes('-v') || args.includes('-p')) {
    [ctx.cwd, ...(ctx.dirs ?? [])].forEach((p, i) => io.out(args.includes('-v') ? `${String(i).padStart(2)}  ${homeAbbrev(ctx, p)}\n` : `${homeAbbrev(ctx, p)}\n`));
    return 0;
  }
  printDirs(ctx, io, args.includes('-l'));
  return 0;
});

define('pushd', (ctx, argv, io) => {
  ctx.dirs ??= [];
  const args = argv.slice(1).map(argString).filter(a => a !== '-n');
  const old = ctx.cwd;
  if (args.length === 0) {
    if (!ctx.dirs.length) {
      io.error('pushd', 'no other directory');
      return 1;
    }
    const target = ctx.dirs.shift();
    const status = changeDirectory(ctx, io, target, false, false);
    if (status) {
      ctx.dirs.unshift(target);
      return status;
    }
    ctx.dirs.unshift(old);
  } else {
    const status = changeDirectory(ctx, io, args[0], false, false);
    if (status) return status;
    ctx.dirs.unshift(old);
  }
  printDirs(ctx, io, false);
  return 0;
});

define('popd', (ctx, argv, io) => {
  ctx.dirs ??= [];
  if (!ctx.dirs.length) {
    io.error('popd', 'directory stack empty');
    return 1;
  }
  const target = ctx.dirs.shift();
  const status = changeDirectory(ctx, io, target, false, false);
  if (status) {
    ctx.dirs.unshift(target);
    return status;
  }
  printDirs(ctx, io, false);
  return 0;
});
