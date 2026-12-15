// @ant: compact_on_build
import fs from 'node:fs';
import { createRequire } from 'node:module';
import os from 'node:os';
import ops from 'ant:internal/shell_ops';
import { encodeOut } from 'ant:internal/shell/bytes';
import { lookupBuiltin } from 'ant:internal/shell/builtins';
import { SCALAR, ShellVariable, windows } from 'ant:internal/shell/context';
import { ShellError, ShellExit, toShellError } from 'ant:internal/shell/errors';
import { IO, flushPipes, write } from 'ant:internal/shell/io';
import { baseFds, Captures, limitsArg, resolvePath, umaskArg } from 'ant:internal/shell/fds';
import { assignSpec, get, isset } from 'ant:internal/shell/variables';

const load = createRequire(import.meta.url);
const whichCache = new Map();

const NOT_FILE = 0;
const PLAIN_FILE = 1;
const EXECUTABLE_FILE = 2;

function fileKind(path) {
  try {
    if (!fs.statSync(path, { throwIfNoEntry: false })?.isFile()) return NOT_FILE;
    if (process.platform === 'win32') return EXECUTABLE_FILE;
    fs.accessSync(path, fs.constants.X_OK);
    return EXECUTABLE_FILE;
  } catch (error) {
    return error?.code === 'EACCES' ? PLAIN_FILE : NOT_FILE;
  }
}

export function executable(path) {
  return fileKind(path) === EXECUTABLE_FILE;
}

function temporaryPath(tempEnv) {
  let path;
  if (tempEnv) for (const [name, value] of tempEnv) if (name === 'PATH') path = value;
  return path;
}

export function which(ctx, name, searchPath) {
  if (windows) {
    const path = searchPath ?? (isset(ctx, 'PATH') ? get(ctx, 'PATH') : '');
    const extensions = isset(ctx, 'PATHEXT') ? get(ctx, 'PATHEXT') : '';
    return windows.findCommand(ctx.cwd, name, path, extensions, executable);
  }
  if (name.includes('/')) return resolvePath(ctx, name);
  const pathVar = searchPath ?? get(ctx, 'PATH');
  const key = pathVar + '\0' + name;
  const cached = whichCache.get(key);
  if (cached && executable(cached)) return cached;
  let plain = null;
  for (let dir of pathVar.split(':')) {
    if (dir === '') dir = '.';
    const candidate = resolvePath(ctx, dir.endsWith('/') ? dir + name : dir + '/' + name);
    const kind = fileKind(candidate);
    if (kind === EXECUTABLE_FILE) {
      if (whichCache.size > 4096) whichCache.clear();
      whichCache.set(key, candidate);
      return candidate;
    }
    if (kind === PLAIN_FILE) plain ??= candidate;
  }
  return plain;
}

export function clearWhich() {
  whichCache.clear();
}

function envList(ctx, extra) {
  if (!ctx.vars.dirty && !extra) return null;
  const out = [];
  const seen = new Map(extra);
  for (const [name, value] of seen) out.push(`${name}=${value}`);
  for (const name of ctx.vars.names()) {
    if (seen.has(name)) continue;
    const variable = ctx.vars.find(name);
    if (!variable || !variable.exported || variable.kind !== SCALAR || variable.value === undefined) continue;
    out.push(`${name}=${variable.value}`);
  }
  return out;
}

export function argvStrings(argv) {
  const out = new Array(argv.length);
  for (let i = 0; i < argv.length; i++) {
    const argument = argv[i];
    const text = typeof argument === 'string' ? argument : String(argument);
    if (text.includes('\0')) throw new TypeError('ant:shell: command arguments cannot contain NUL bytes');
    out[i] = encodeOut(text);
  }
  return out;
}

function commandNotFound(name) {
  return `ant:shell: ${name}: command not found\n`;
}

export function externalStage(plan, ctx, argv, tempEnv) {
  const name = argv[0];
  const path = name === '' ? null : which(ctx, name, temporaryPath(tempEnv));
  if (!path) {
    ops.native(plan, '', commandNotFound(name), 127);
    return;
  }
  if (windows && /\.(cmd|bat)$/i.test(path)) {
    const shell = (isset(ctx, 'COMSPEC') && get(ctx, 'COMSPEC')) || process.env.ComSpec || process.env.COMSPEC || 'cmd.exe';
    const args = windows.batchArguments(path, argv.slice(1));
    ops.external(plan, shell, args, envList(ctx, tempEnv), true);
    return;
  }
  if (!windows && name.includes('/')) {
    let st = null;
    try {
      st = fs.statSync(path);
    } catch (error) {
      if (error?.code === 'ENOTDIR') {
        ops.native(plan, '', `ant:shell: ${name}: Not a directory\n`, 126);
        return;
      }
    }
    if (!st) {
      ops.native(plan, '', `ant:shell: ${name}: No such file or directory\n`, 127);
      return;
    }
    if (st.isDirectory()) {
      ops.native(plan, '', `ant:shell: ${name}: Is a directory\n`, 126);
      return;
    }
  }
  ops.external(plan, path, argv, envList(ctx, tempEnv));
}

function tempEnvOf(ctx, frame) {
  if (!frame || frame.size === 0) return null;
  const list = [];
  for (const [name, variable] of frame) if (variable.kind === SCALAR && variable.value !== undefined) list.push([name, variable.value]);
  return list;
}

export async function finishPlan(ctx, plan, caps) {
  const flushed = flushPipes(ctx);
  if (flushed) await flushed;
  if (ctx.job !== null) ops.spawned(plan).then(pids => ctx.job.onPids(pids));
  const pending = ops.submit(plan);
  const result = await (ctx.root.waitForPlan ? ctx.root.waitForPlan(ctx, pending) : pending);
  caps.deliver(result);
  if (result.diagnostics) await write(ctx, 2, result.diagnostics);
  ctx.root.signal = result.signalCode;
  return result.statuses;
}

export async function runExternal(ctx, argv, frame, redirs) {
  const plan = ops.plan(ctx.cwd, umaskArg(ctx), ctx.limits === null ? undefined : limitsArg(ctx));
  const caps = new Captures(plan);
  baseFds(plan, ctx.fds, caps);
  externalStage(plan, ctx, argv, tempEnvOf(ctx, frame));
  if (redirs && !load('ant:internal/shell/redirects').stageRedirs(plan, 0, ctx, redirs)) return 1;
  const statuses = await finishPlan(ctx, plan, caps);
  return statuses[0];
}

export function pushFrame(ctx, frame) {
  ctx.vars.frames.push(frame);
}

export function popFrame(ctx, frame) {
  const frames = ctx.vars.frames;
  const at = frames.lastIndexOf(frame);
  if (at > 0) frames.splice(at, 1);
}

export function pushTemporaryFrame(ctx) {
  const frame = new Map();
  pushFrame(ctx, frame);
  return frame;
}

export function setTemporaryVariable(ctx, frame, spec) {
  let variable = frame.get(spec.n);
  if (!variable) {
    const existing = ctx.vars.find(spec.n);
    if (existing && existing.readonly) throw new ShellError(`${spec.n}: readonly variable`);
    variable = existing ? existing.clone() : new ShellVariable(undefined);
    variable.deleted = false;
    variable.exported = true;
    frame.set(spec.n, variable);
  }
  assignSpec(ctx, spec, variable);
}

export function enabledBuiltin(ctx, name) {
  if (ctx.root.disabled !== null && ctx.root.disabled.has(name)) return undefined;
  return lookupBuiltin(name);
}

export function checkBuiltinArgs(argv) {
  for (let i = 1; i < argv.length; i++) {
    if (typeof argv[i] === 'string' && argv[i].includes('\0')) throw new TypeError('ant:shell: command arguments cannot contain NUL bytes');
  }
}

export function reportBuiltinError(io, error) {
  io.error('', error.message);
  return error.status;
}

function flushAndThrow(io, error) {
  const flushed = io.flush();
  if (typeof flushed === 'boolean') throw error;
  return flushed.then(() => {
    throw error;
  });
}

function finishBuiltin(ctx, builtin, io, status = 0) {
  if (status && builtin.special && io.errs !== null && ctx.opts.posix) {
    return flushAndThrow(io, new ShellExit(status));
  }
  const flushed = io.flush();
  if (typeof flushed === 'boolean') return flushed ? status : status || 1;
  return flushed.then(ok => ok ? status : status || 1);
}

function failBuiltin(ctx, builtin, io, error) {
  const shellError = toShellError(error);
  if (!shellError || shellError.fatal) return flushAndThrow(io, error);
  return finishBuiltin(ctx, builtin, io, reportBuiltinError(io, shellError));
}

export function invokeBuiltin(ctx, builtin, argv) {
  checkBuiltinArgs(argv);
  const io = new IO(ctx);
  let result;
  try {
    result = builtin.run(ctx, argv, io);
  } catch (error) {
    return failBuiltin(ctx, builtin, io, error);
  }
  if (result && typeof result.then === 'function') {
    return result.then(
      status => finishBuiltin(ctx, builtin, io, status),
      error => failBuiltin(ctx, builtin, io, error)
    );
  }
  return finishBuiltin(ctx, builtin, io, result);
}

export const SIGNALS = [
  null, 'HUP', 'INT', 'QUIT', 'ILL', 'TRAP', 'ABRT', 'EMT', 'FPE', 'KILL', 'BUS', 'SEGV', 'SYS', 'PIPE', 'ALRM', 'TERM',
  'URG', 'STOP', 'TSTP', 'CONT', 'CHLD', 'TTIN', 'TTOU', 'IO', 'XCPU', 'XFSZ', 'VTALRM', 'PROF', 'WINCH', 'INFO', 'USR1', 'USR2'
];

export function signalNumber(name) {
  const os_signals = os.constants && os.constants.signals;
  const key = 'SIG' + name;
  if (os_signals && typeof os_signals[key] === 'number') return os_signals[key];
  const index = SIGNALS.indexOf(name);
  return index > 0 ? index : 0;
}
