import fs from 'node:fs';
import os from 'node:os';
import { isatty } from 'node:tty';
import ops from 'ant:internal/shell_ops';
import { EMPTY, Sink, decodeBytes, encodeOut } from 'ant:internal/shell/bytes';
import { lookupBuiltin } from 'ant:internal/shell/builtins';
import { compileSource } from 'ant:internal/shell/compiler';
import { Ctx, DEFAULT_OPTS, SCALAR, ShellVariable, windows } from 'ant:internal/shell/context';
import { ShellError, ShellExit, ShellReturn, toShellError } from 'ant:internal/shell/errors';
import {
  appendInterpolation, arrayKeys, assignParameter, changeCase, expandFields, expandPattern, expandRegex,
  expandString, expandTilde, parameterLength, parameterNames, replacePattern, resolveIndirectName,
  shellQuote, sliceParameter, throwParameterError, transformParameter, trimPattern
} from 'ant:internal/shell/expansion';
import { IO, errorMessage, fillStream, flushEntry, flushPipes, write } from 'ant:internal/shell/io';
import { ereToRegExp, matchPattern } from 'ant:internal/shell/pattern';
import {
  allocFd, applyRedirects, baseFds, Captures, errnoText, FD_DUP, limitsArg, makePermanent,
  needsShellRedirs, readBytes, resolvePath, resolveRedirectTarget, restoreRedirects, runPost, stageFds,
  stageRedirs, takePost, umaskArg
} from 'ant:internal/shell/redirects';
import {
  arithmetic, assignSpec, AssignWord, AT_INDEX, evaluateArithmetic, get, isset, setArray, setVar,
  STAR_INDEX, throwArithmeticError
} from 'ant:internal/shell/variables';

const whichCache = new Map();

function executable(path) {
  try {
    const st = fs.statSync(path);
    if (!st.isFile()) return false;
    if (process.platform === 'win32') return true;
    fs.accessSync(path, fs.constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

export function which(ctx, name) {
  if (windows) {
    const path = isset(ctx, 'PATH') ? get(ctx, 'PATH') : '';
    const extensions = isset(ctx, 'PATHEXT') ? get(ctx, 'PATHEXT') : '';
    return windows.findCommand(ctx.cwd, name, path, extensions, executable);
  }
  if (name.includes('/')) return resolvePath(ctx, name);
  const pathVar = get(ctx, 'PATH');
  const key = pathVar + '\0' + name;
  const cached = whichCache.get(key);
  if (cached && executable(cached)) return cached;
  for (let dir of pathVar.split(':')) {
    if (dir === '') dir = '.';
    const candidate = resolvePath(ctx, dir.endsWith('/') ? dir + name : dir + '/' + name);
    if (executable(candidate)) {
      if (whichCache.size > 4096) whichCache.clear();
      whichCache.set(key, candidate);
      return candidate;
    }
  }
  return null;
}

export function clearWhich() {
  whichCache.clear();
}

function envList(ctx, extra) {
  if (!ctx.vars.dirty && !extra) return null;
  const out = [];
  const seen = new Set();
  if (extra) {
    for (const [name, value] of extra) {
      if (seen.has(name)) continue;
      seen.add(name);
      out.push(`${name}=${value}`);
    }
  }
  for (const name of ctx.vars.names()) {
    if (seen.has(name)) continue;
    const variable = ctx.vars.find(name);
    if (!variable || !variable.exported || variable.kind !== SCALAR || variable.value === undefined) continue;
    out.push(`${name}=${variable.value}`);
  }
  return out;
}

function argvStrings(argv) {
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

function externalStage(plan, ctx, argv, tempEnv) {
  const name = argv[0];
  const path = name === '' ? null : which(ctx, name);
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
    } catch {}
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

async function finishPlan(ctx, plan, caps) {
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

async function runExternal(ctx, argv, frame, redirs) {
  const plan = ops.plan(ctx.cwd, umaskArg(ctx), ctx.limits === null ? undefined : limitsArg(ctx));
  const caps = new Captures(plan);
  baseFds(plan, ctx.fds, caps);
  externalStage(plan, ctx, argv, tempEnvOf(ctx, frame));
  if (redirs && !stageRedirs(plan, 0, ctx, redirs)) return 1;
  const statuses = await finishPlan(ctx, plan, caps);
  return statuses[0];
}

function pushFrame(ctx, frame) {
  ctx.vars.frames.push(frame);
}

function popFrame(ctx, frame) {
  const frames = ctx.vars.frames;
  const at = frames.lastIndexOf(frame);
  if (at > 0) frames.splice(at, 1);
}

function pushTemporaryFrame(ctx) {
  const frame = new Map();
  pushFrame(ctx, frame);
  return frame;
}

function setTemporaryVariable(ctx, frame, spec) {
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

function trace(ctx, argv, frame) {
  const ps4 = get(ctx, 'PS4');
  const parts = [];
  if (frame) for (const [name, variable] of frame) parts.push(`${name}=${traceWord(String(variable.value ?? ''))}`);
  for (const a of argv) parts.push(traceWord(String(a)));
  return write(ctx, 2, `${ps4}${parts.join(' ')}\n`);
}

function traceWord(word) {
  return /^[A-Za-z0-9_@%+=:,./-]+$/.test(word) ? word : shellQuote(word);
}

export function enabledBuiltin(ctx, name) {
  if (ctx.root.disabled !== null && ctx.root.disabled.has(name)) return undefined;
  return lookupBuiltin(name);
}

function checkBuiltinArgs(argv) {
  for (let i = 1; i < argv.length; i++) {
    if (typeof argv[i] === 'string' && argv[i].includes('\0')) throw new TypeError('ant:shell: command arguments cannot contain NUL bytes');
  }
}

function reportBuiltinError(io, error) {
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

function invokeBuiltin(ctx, builtin, argv) {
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

function runCommand(ctx, argv, frame, redirs) {
  if (ctx.opts.n) throw new ShellExit(ctx.status);
  if (ctx.job !== null && ctx.job.killed) throw new ShellExit(128 + ctx.job.killed);
  if (ctx.root.abort !== null) throw new ShellExit(ctx.root.abort.status);
  if (ctx.post !== null || (ctx.traps !== null && ctx.traps.DEBUG && !ctx.inTrap)) return runTrapped(ctx, argv, frame, redirs);
  if (frame === null && redirs === null && argv.length !== 0 && !ctx.opts.x && !ctx.opts.expand_aliases) {
    const name = argv[0];
    if (typeof name === 'string' && name !== 'exec' && !ctx.funcs.get(name)) {
      const builtin = enabledBuiltin(ctx, name);
      if (builtin) {
        if (name.includes('\0')) throw new TypeError('ant:shell: command arguments cannot contain NUL bytes');
        const last = argv[argv.length - 1];
        const result = invokeBuiltin(ctx, builtin, argv);
        if (typeof result === 'number') {
          ctx.lastArgument = last;
          return (ctx.status = result);
        }
        return result.then(status => {
          ctx.lastArgument = last;
          return (ctx.status = status);
        });
      }
    }
  }
  return runSlow(ctx, argv, frame, redirs);
}

async function runSlow(ctx, argv, frame, redirs) {
  if (frame && !(frame instanceof Map)) {
    const specs = frame;
    frame = pushTemporaryFrame(ctx);
    try {
      for (const spec of specs) setTemporaryVariable(ctx, frame, spec);
    } catch (error) {
      popFrame(ctx, frame);
      throw error;
    }
  }
  try {
    if (argv.length === 0) {
      if (frame) {
        const temp = frame;
        popFrame(ctx, temp);
        frame = null;
        for (const [name, variable] of temp) assignSpec(ctx, { n: name, i: undefined, v: variable.value ?? '', a: null, p: false });
      }
      if (redirs) {
        const token = await applyRedirects(ctx, redirs);
        if (!token) return (ctx.status = 1);
        await restoreRedirects(ctx, token);
      }
      return (ctx.status = 0);
    }
    if (ctx.opts.x) {
      const traced = trace(ctx, argv, frame);
      if (traced !== true && traced !== false) await traced;
    }
    const name = typeof argv[0] === 'string' ? argv[0] : String(argv[0]);
    if (name.includes('\0')) throw new TypeError('ant:shell: command arguments cannot contain NUL bytes');
    if (name === 'exec' && argv.length === 1) {
      if (redirs) {
        const token = await applyRedirects(ctx, redirs);
        if (!token) return (ctx.status = 1);
        await makePermanent(ctx, token);
      }
      return (ctx.status = 0);
    }
    if (redirs && needsShellRedirs(redirs)) {
      const token = await applyRedirects(ctx, redirs);
      if (!token) return (ctx.status = 1);
      const temp = frame;
      frame = null;
      try {
        return (ctx.status = await runSlow(ctx, argv, temp, null));
      } finally {
        await restoreRedirects(ctx, token);
      }
    }
    if (ctx.opts.expand_aliases && aliasView(ctx) && aliasView(ctx).has(name) && !(ctx.aliasing && ctx.aliasing.has(name))) {
      return (ctx.status = await runAlias(ctx, name, argv, redirs));
    }
    const fn = ctx.funcs.get(name);
    if (fn) return (ctx.status = await callFunction(ctx, fn, argv, frame, redirs));
    const builtin = enabledBuiltin(ctx, name);
    if (builtin) return (ctx.status = await runBuiltin(ctx, builtin, argv, redirs));
    return (ctx.status = await runExternal(ctx, argvStrings(argv), frame, redirs));
  } finally {
    if (frame) popFrame(ctx, frame);
    if (argv.length !== 0) ctx.lastArgument = argv[argv.length - 1];
  }
}

function aliasView(ctx) {
  return ctx.root.aliasView !== undefined ? ctx.root.aliasView : ctx.root.aliases;
}

function snapshotAliases(ctx) {
  const root = ctx.root;
  root.aliasView = root.aliases ? new Map(root.aliases) : null;
}

function printSourceLine(ctx, text) {
  return write(ctx, 2, text + '\n');
}

async function runAlias(ctx, name, argv, redirs) {
  const text = aliasView(ctx).get(name) + (argv.length > 1 ? ' ' + argv.slice(1).map(a => shellQuote(String(a))).join(' ') : '');
  const token = redirs ? await applyRedirects(ctx, redirs) : null;
  if (redirs && !token) return 1;
  (ctx.aliasing ??= new Set()).add(name);
  try {
    return await evalString(ctx, text, 'alias');
  } finally {
    ctx.aliasing.delete(name);
    if (token) await restoreRedirects(ctx, token);
  }
}

async function runTrapped(ctx, argv, frame, redirs) {
  const post = takePost(ctx);
  try {
    if (ctx.traps !== null && ctx.traps.DEBUG && !ctx.inTrap) {
      ctx.inTrap = true;
      const status = ctx.status;
      ctx.command = argv.map(String).join(' ');
      try {
        await evalString(ctx, ctx.traps.DEBUG, 'trap');
      } finally {
        ctx.inTrap = false;
      }
      ctx.status = status;
    }
    return (ctx.status = await runSlow(ctx, argv, frame, redirs));
  } finally {
    if (post) {
      const status = ctx.status;
      await runPost(post);
      ctx.status = status;
    }
  }
}

export async function runCommandOnly(ctx, argv, frame, redirs, allowBuiltins = true) {
  const name = String(argv[0]);
  const builtin = allowBuiltins ? enabledBuiltin(ctx, name) : null;
  if (builtin) return runBuiltin(ctx, builtin, argv, redirs);
  return runExternal(ctx, argvStrings(argv), frame, redirs);
}

async function runBuiltin(ctx, builtin, argv, redirs) {
  if (!redirs) return invokeBuiltin(ctx, builtin, argv);
  const token = await applyRedirects(ctx, redirs);
  if (!token) return 1;
  try {
    return await invokeBuiltin(ctx, builtin, argv);
  } finally {
    await restoreRedirects(ctx, token);
  }
}

async function callFunction(ctx, fn, argv, frame, redirs) {
  let token = null;
  if (redirs) {
    token = await applyRedirects(ctx, redirs);
    if (!token) return 1;
  }
  const root = ctx.root;
  if (++root.funcDepth > 2000) {
    root.funcDepth--;
    if (token) await restoreRedirects(ctx, token);
    throw new ShellError(`${fn.name}: maximum function nesting level exceeded`, 1, true);
  }
  const local = new Map();
  pushFrame(ctx, local);
  const savedArguments = ctx.positionalArgs;
  const savedSuppressionDepth = ctx.errexitSuppressionDepth;
  ctx.positionalArgs = argvStrings(argv).slice(1);
  ctx.functionStack.push(fn.name);
  (ctx.functionLines ??= []).push(ctx.lineNumber);
  let status;
  try {
    status = await fn.body(ctx);
  } catch (error) {
    if (!(error instanceof ShellReturn)) throw error;
    status = error.status;
  } finally {
    if (ctx.traps !== null && ctx.traps.RETURN && !ctx.inTrap) {
      ctx.inTrap = true;
      const saved = ctx.status;
      try {
        await evalString(ctx, ctx.traps.RETURN, 'trap');
      } catch {}
      ctx.inTrap = false;
      ctx.status = saved;
    }
    root.funcDepth--;
    popFrame(ctx, local);
    ctx.errexitSuppressionDepth = savedSuppressionDepth;
    ctx.positionalArgs = savedArguments;
    ctx.functionStack.pop();
    ctx.functionLines.pop();
    if (local.savedOpts) ctx.opts = Object.assign(Object.create(DEFAULT_OPTS), local.savedOpts);
    if (token) await restoreRedirects(ctx, token);
  }
  return (ctx.status = status);
}

async function executeSubshell(subshell, fn) {
  let status;
  try {
    await fn(subshell);
    status = subshell.status;
  } catch (error) {
    if (error instanceof ShellExit || error instanceof ShellReturn) status = error.status;
    else {
      const shellError = toShellError(error);
      if (!shellError) throw error;
      await errorMessage(subshell, shellError.message);
      status = shellError.status;
    }
  }
  return runExitTrap(subshell, status);
}

async function runExitTrap(ctx, status) {
  const trap = ctx.traps && ctx.traps.EXIT;
  if (!trap) return status;
  delete ctx.traps.EXIT;
  ctx.status = status;
  try {
    await evalString(ctx, trap);
  } catch (error) {
    if (error instanceof ShellExit) return error.status;
    if (!(error instanceof ShellReturn) && !(error instanceof ShellError)) throw error;
  }
  return status;
}

export async function evalString(ctx, text, name = 'eval') {
  if (!text.trim()) return (ctx.status = 0);
  let fn;
  try {
    fn = compileSource(text, name, ctx.opts.extglob);
  } catch (error) {
    if (error instanceof SyntaxError) {
      await errorMessage(ctx, String(error.message).replace(/^ant:shell: /, ''));
      return (ctx.status = 2);
    }
    throw error;
  }
  await fn(runtimeBindings, ctx, []);
  return ctx.status;
}

async function runSubshellGroup(ctx, fn) {
  const subshell = ctx.subshell();
  ctx.status = await executeSubshell(subshell, fn);
  return ctx.status;
}

async function commandSubstitution(ctx, fn) {
  const subshell = ctx.subshell();
  const sink = new Sink();
  subshell.fds[1] = { kind: 'capture', sink };
  if (!ctx.opts.inherit_errexit) subshell.opts.e = false;
  ctx.substitutionStatus = await executeSubshell(subshell, fn);
  if (!ctx.opts.posix) ctx.status = ctx.substitutionStatus;
  let text = sink.text();
  let end = text.length;
  while (end > 0 && text.charCodeAt(end - 1) === 10) end--;
  if (end !== text.length) text = text.slice(0, end);
  if (text.includes('\0')) text = text.replace(/\0/g, '');
  return text;
}

async function fileSubstitution(ctx, target) {
  try {
    const text = decodeBytes(await readBytes(resolvePath(ctx, target)));
    ctx.substitutionStatus = 0;
    return text.replace(/\n+$/, '');
  } catch (error) {
    await errorMessage(ctx, `${target}: ${errnoText(error)}`);
    ctx.substitutionStatus = 1;
    return '';
  }
}

function freeProcsubFd(ctx) {
  for (let fd = 9; fd >= 3; fd--) if (!ctx.fds[fd]) return fd;
  return -1;
}

async function processSubstitution(ctx, dir, fn) {
  const fd = freeProcsubFd(ctx);
  if (fd < 0) throw new ShellError('process substitution: no free file descriptor');
  const [readFd, writeFd] = ops.pipe();
  const subshell = ctx.subshell();
  if (dir === '<') {
    const out = { kind: 'host', fd: writeFd, pipe: true, buf: null };
    subshell.fds[1] = out;
    executeSubshell(subshell, async child => {
      try {
        await fn(child);
      } finally {
        try {
          await flushEntry(out);
        } catch {}
        ops.close(writeFd);
      }
    }).catch(() => {});
    const entry = { kind: 'stream', fd: readFd, data: EMPTY, pos: 0, eof: false };
    ctx.fds[fd] = entry;
    (ctx.post ??= []).push(async () => {
      ops.close(readFd);
      if (ctx.fds[fd] === entry) ctx.fds[fd] = undefined;
    });
  } else {
    subshell.fds[0] = { kind: 'stream', fd: readFd, data: EMPTY, pos: 0, eof: false };
    const job = executeSubshell(subshell, async child => {
      try {
        await fn(child);
      } finally {
        ops.close(readFd);
      }
    });
    const entry = { kind: 'host', fd: writeFd, pipe: true, buf: null };
    ctx.fds[fd] = entry;
    (ctx.post ??= []).push(async () => {
      try {
        await flushEntry(entry);
      } catch {}
      ops.close(writeFd);
      if (ctx.fds[fd] === entry) ctx.fds[fd] = undefined;
      await job;
    });
  }
  return `/dev/fd/${fd}`;
}

const PSEUDO_PID_BASE = 1 << 30;

function startJob(ctx, subshell, fn, text) {
  const root = ctx.root;
  const n = ++root.jobCounter;
  const job = { n, text, pid: 0, pids: new Set(), done: false, status: 0, promise: null, killed: 0, onPids: null, spawned: null };
  let markSpawned;
  job.spawned = new Promise(resolve => (markSpawned = resolve));
  job.onPids = pids => {
    if (!pids) return;
    for (const pid of pids) {
      if (!pid) continue;
      job.pids.add(pid);
      if (!job.pid) {
        job.pid = pid;
        markSpawned();
      }
    }
  };
  subshell.job = job;
  job.promise = executeSubshell(subshell, fn).then(
    status => {
      job.done = true;
      job.status = status;
      markSpawned();
      return status;
    },
    error => {
      job.done = true;
      job.status = 1;
      job.error = error;
      markSpawned();
      return 1;
    }
  );
  (root.jobs ??= new Map()).set(n, job);
  return job;
}

async function settleJobPid(ctx, job) {
  await Promise.race([job.spawned, new Promise(resolve => setTimeout(resolve, 0))]);
  if (!job.pid) job.pid = PSEUDO_PID_BASE + job.n;
  ctx.lastBg = job.pid;
  return job;
}

async function startBackgroundJob(ctx, fn, text) {
  const child = ctx.subshell();
  if (child.fds[0]?.kind === 'host' && child.fds[0].fd === 0) child.fds[0] = { kind: 'null' };
  const job = startJob(ctx, child, fn, text || '');
  await settleJobPid(ctx, job);
}

async function startCoprocess(ctx, name, fn, text) {
  const [inRead, inWrite] = ops.pipe();
  const [outRead, outWrite] = ops.pipe();
  const subshell = ctx.subshell();
  const outEntry = { kind: 'host', fd: outWrite, pipe: true, buf: null };
  subshell.fds[0] = { kind: 'stream', fd: inRead, data: EMPTY, pos: 0, eof: false };
  subshell.fds[1] = outEntry;
  const job = startJob(ctx, subshell, async child => {
    try {
      await fn(child);
    } finally {
      try {
        await flushEntry(outEntry);
      } catch {}
      ops.close(outWrite);
      ops.close(inRead);
    }
  }, text || '');
  const readFd = allocFd(ctx, 60);
  ctx.fds[readFd] = { kind: 'stream', fd: outRead, data: EMPTY, pos: 0, eof: false, rootOwned: true };
  const writeFd = allocFd(ctx, 60);
  ctx.fds[writeFd] = { kind: 'host', fd: inWrite, pipe: true, buf: null, rootOwned: true };
  const owned = (ctx.root.owned ??= new Set());
  owned.add(outRead);
  owned.add(inWrite);
  await settleJobPid(ctx, job);
  setArray(ctx, name, [[null, String(readFd), 0], [null, String(writeFd), 0]], false);
  setVar(ctx, `${name}_PID`, undefined, String(job.pid));
  ctx.status = 0;
}

export function findJob(ctx, spec) {
  const jobs = ctx.root.jobs;
  if (!jobs || jobs.size === 0) return null;
  const list = [...jobs.values()];
  if (!spec.startsWith('%')) {
    const pid = Number(spec);
    return list.find(job => job.pid === pid || job.pids.has(pid)) || null;
  }
  const body = spec.slice(1);
  if (body === '' || body === '%' || body === '+') return list[list.length - 1];
  if (body === '-') return list[list.length - 2] || list[list.length - 1];
  if (/^[0-9]+$/.test(body)) return jobs.get(Number(body)) || null;
  if (body.startsWith('?')) return list.find(job => job.text.includes(body.slice(1))) || null;
  return list.find(job => job.text.startsWith(body)) || null;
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

export function signalJob(job, signal) {
  const number = signalNumber(signal);
  let delivered = false;
  for (const pid of job.pids) {
    try {
      process.kill(pid, signal === '0' ? 0 : 'SIG' + signal);
      delivered = true;
    } catch {}
  }
  if (signal !== '0' && !job.done) {
    job.killed = number || 15;
    delivered = true;
  }
  return delivered || !job.done;
}

const signalTraps = new Map();

function signalListener(signal) {
  return () => {
    const entries = signalTraps.get(signal);
    if (!entries) return;
    for (const ctx of entries) {
      const action = ctx.traps && ctx.traps[signal];
      if (!action) continue;
      ctx.trapChain = (ctx.trapChain || Promise.resolve()).then(async () => {
        const status = ctx.status;
        try {
          await evalString(ctx, action, 'trap');
          ctx.status = status;
        } catch (error) {
          if (error instanceof ShellExit) ctx.root.abort = { status: error.status };
        }
      });
    }
  };
}

export function setSignalTrap(ctx, signal, active) {
  if (signal === 'EXIT' || signal === 'ERR' || signal === 'DEBUG' || signal === 'RETURN' || signal === 'KILL' || signal === 'STOP') return;
  let entries = signalTraps.get(signal);
  if (active) {
    if (!entries) {
      entries = new Set();
      entries.listener = signalListener(signal);
      signalTraps.set(signal, entries);
      try {
        process.on('SIG' + signal, entries.listener);
      } catch {}
    }
    entries.add(ctx);
    (ctx.root.signalCtxs ??= new Set()).add(ctx);
  } else if (entries) {
    entries.delete(ctx);
    if (entries.size === 0) {
      try {
        process.removeListener('SIG' + signal, entries.listener);
      } catch {}
      signalTraps.delete(signal);
    }
  }
}

function releaseSignalTraps(root) {
  if (!root.signalCtxs) return;
  for (const ctx of root.signalCtxs) for (const signal of Object.keys(ctx.traps || {})) setSignalTrap(ctx, signal, false);
  root.signalCtxs = null;
}

async function readLine(ctx) {
  const input = ctx.fds[0];
  if (!input) return null;
  if (input.kind === 'stream') await fillStream(ctx, input, 10, 0);
  if (input.kind === 'bytes' || input.kind === 'stream') {
    if (input.pos >= input.data.length) return null;
    let end = input.data.indexOf(10, input.pos);
    const found = end !== -1;
    if (!found) end = input.data.length;
    const line = decodeBytes(input.data.subarray(input.pos, end));
    input.pos = found ? end + 1 : end;
    return line;
  }
  if (input.kind === 'host') {
    const bytes = [];
    const buf = Buffer.alloc(1);
    for (;;) {
      let n = 0;
      try {
        n = fs.readSync(input.fd, buf, 0, 1, null);
      } catch {}
      if (n <= 0) return bytes.length ? decodeBytes(Uint8Array.from(bytes)) : null;
      if (buf[0] === 10) return decodeBytes(Uint8Array.from(bytes));
      bytes.push(buf[0]);
    }
  }
  return null;
}

async function select(ctx, state) {
  const items = state.items;
  for (;;) {
    if (state.m) {
      const width = String(items.length).length;
      let menu = '';
      items.forEach((item, i) => (menu += `${String(i + 1).padStart(width)}) ${item}\n`));
      await write(ctx, 2, menu);
      state.m = false;
    }
    await write(ctx, 2, isset(ctx, 'PS3', undefined, false) ? get(ctx, 'PS3') : '#? ');
    const line = await readLine(ctx);
    if (line === null) {
      await write(ctx, 2, '\n');
      ctx.status = 1;
      return null;
    }
    setVar(ctx, 'REPLY', undefined, line);
    if (line.trim() === '') {
      state.m = true;
      continue;
    }
    const n = /^[0-9]+$/.test(line.trim()) ? Number(line.trim()) : 0;
    return n >= 1 && n <= items.length ? items[n - 1] : '';
  }
}

function defineFunction(ctx, name, body, text) {
  ctx.funcs.set(name, { name, body, text });
}

function checkStatus(ctx) {
  if (ctx.status === 0 || ctx.errexitSuppressionDepth > 0) return;
  const trap = ctx.traps && ctx.traps.ERR;
  if (trap) return errTrap(ctx, trap);
  if (ctx.opts.e) throw new ShellExit(ctx.status);
}

async function errTrap(ctx, trap) {
  const status = ctx.status;
  ctx.errexitSuppressionDepth++;
  try {
    await evalString(ctx, trap, 'trap');
  } finally {
    ctx.errexitSuppressionDepth--;
  }
  ctx.status = status;
  if (ctx.opts.e) throw new ShellExit(status);
}

function parseReturnStatus(ctx, argv) {
  if (argv.length < 2) return ctx.status;
  const argument = String(argv[1]);
  if (!/^-?[0-9]+$/.test(argument)) {
    errorMessage(ctx, `return: ${argument}: numeric argument required`);
    return 2;
  }
  return Number(argument) & 255;
}

function returnFromFunction(ctx, argv) {
  return (ctx.status = parseReturnStatus(ctx, argv));
}

function createReturnSignal(ctx, argv) {
  return new ShellReturn(parseReturnStatus(ctx, argv));
}

function setLoopVariable(ctx, name, value) {
  setVar(ctx, name, undefined, value);
}

function positionalArguments(ctx) {
  return ctx.positionalArgs.slice();
}

function matchCasePattern(ctx, value, pattern) {
  return matchPattern(value, pattern, ctx.opts.nocasematch, ctx.opts.extglob);
}

function matchConditionPattern(ctx, value, pattern) {
  return matchPattern(value, pattern, ctx.opts.nocasematch, true);
}

const regexCache = new Map();

function matchRegex(ctx, value, source) {
  let regex = regexCache.get(source);
  if (!regex) {
    try {
      regex = ereToRegExp(source);
    } catch {
      try {
        regex = new RegExp(source);
      } catch {
        ctx.status = 2;
        return false;
      }
    }
    if (regexCache.size > 512) regexCache.clear();
    regexCache.set(source, regex);
  }
  if (ctx.opts.nocasematch && !regex.flags.includes('i')) regex = new RegExp(regex.source, regex.flags + 'i');
  const matches = regex.exec(value);
  const variable = ctx.vars.writable('BASH_REMATCH');
  variable.setIndexed(matches ? Array.from(matches, x => x ?? '') : []);
  return !!matches;
}

function statOf(path, link = false) {
  try {
    return link ? fs.lstatSync(path) : fs.statSync(path);
  } catch {
    return null;
  }
}

function access(path, mode) {
  try {
    fs.accessSync(path, mode);
    return true;
  } catch {
    return false;
  }
}

function testInteger(text, inCond, ctx) {
  if (inCond) return evaluateArithmetic(ctx, text);
  const integerText = text.trim();
  if (!/^[-+]?[0-9]+$/.test(integerText)) throw new ShellError(`${text}: integer expression expected`, 2);
  return Number(integerText);
}

export function testUnary(ctx, op, operand) {
  switch (op) {
    case '-n': return operand !== '';
    case '-z': return operand === '';
    case '-v': return isset(ctx, operand, undefined, false) || (/\[/.test(operand) && isset(ctx, operand, undefined, false));
    case '-o': return !!ctx.opts[operand] || (operand === 'errexit' && ctx.opts.e) || (operand === 'nounset' && ctx.opts.u) || (operand === 'xtrace' && ctx.opts.x) || (operand === 'noglob' && ctx.opts.f) || (operand === 'noclobber' && ctx.opts.C);
    case '-t': {
      const entry = /^[0-9]+$/.test(operand) && ctx.fds[Number(operand)];
      return entry?.kind === 'host' && isatty(entry.fd);
    }
    case '-R': return false;
  }
  const path = resolvePath(ctx, operand);
  if (operand === '') return false;
  switch (op) {
    case '-e': case '-a': return statOf(path) !== null;
    case '-f': return statOf(path)?.isFile() ?? false;
    case '-d': return statOf(path)?.isDirectory() ?? false;
    case '-h': case '-L': return statOf(path, true)?.isSymbolicLink() ?? false;
    case '-s': return (statOf(path)?.size ?? 0) > 0;
    case '-r': return access(path, fs.constants.R_OK);
    case '-w': return access(path, fs.constants.W_OK);
    case '-x': return access(path, fs.constants.X_OK);
    case '-b': return statOf(path)?.isBlockDevice() ?? false;
    case '-c': return statOf(path)?.isCharacterDevice() ?? false;
    case '-p': return statOf(path)?.isFIFO() ?? false;
    case '-S': return statOf(path)?.isSocket() ?? false;
    case '-g': return ((statOf(path)?.mode ?? 0) & 0o2000) !== 0;
    case '-u': return ((statOf(path)?.mode ?? 0) & 0o4000) !== 0;
    case '-k': return ((statOf(path)?.mode ?? 0) & 0o1000) !== 0;
    case '-O': {
      const st = statOf(path);
      return !!st && typeof process.geteuid === 'function' && st.uid === process.geteuid();
    }
    case '-G': {
      const st = statOf(path);
      return !!st && typeof process.getegid === 'function' && st.gid === process.getegid();
    }
    case '-N': {
      const st = statOf(path);
      return !!st && st.mtimeMs > st.atimeMs;
    }
  }
  throw new ShellError(`${op}: unary operator expected`, 2);
}

export function testBinary(ctx, op, left, right, inCond) {
  switch (op) {
    case '=': case '==': return left === right;
    case '!=': return left !== right;
    case '<': return left < right;
    case '>': return left > right;
    case '-eq': return testInteger(left, inCond, ctx) === testInteger(right, inCond, ctx);
    case '-ne': return testInteger(left, inCond, ctx) !== testInteger(right, inCond, ctx);
    case '-lt': return testInteger(left, inCond, ctx) < testInteger(right, inCond, ctx);
    case '-le': return testInteger(left, inCond, ctx) <= testInteger(right, inCond, ctx);
    case '-gt': return testInteger(left, inCond, ctx) > testInteger(right, inCond, ctx);
    case '-ge': return testInteger(left, inCond, ctx) >= testInteger(right, inCond, ctx);
    case '-nt': {
      const leftStat = statOf(resolvePath(ctx, left));
      const rightStat = statOf(resolvePath(ctx, right));
      return !!leftStat && (!rightStat || leftStat.mtimeMs > rightStat.mtimeMs);
    }
    case '-ot': {
      const leftStat = statOf(resolvePath(ctx, left));
      const rightStat = statOf(resolvePath(ctx, right));
      return !!rightStat && (!leftStat || leftStat.mtimeMs < rightStat.mtimeMs);
    }
    case '-ef': {
      const leftStat = statOf(resolvePath(ctx, left));
      const rightStat = statOf(resolvePath(ctx, right));
      return !!leftStat && !!rightStat && leftStat.dev === rightStat.dev && leftStat.ino === rightStat.ino;
    }
  }
  throw new ShellError(`${op}: binary operator expected`, 2);
}

function now() {
  return Date.now();
}

function printTiming(ctx, start) {
  const elapsed = (Date.now() - start) / 1000;
  const minutes = Math.floor(elapsed / 60);
  const seconds = (elapsed - minutes * 60).toFixed(3);
  return write(ctx, 2, `\nreal\t${minutes}m${seconds}s\nuser\t0m0.000s\nsys\t0m0.000s\n`);
}

function commandStage(argv, assigns, redirs) {
  return { argv, assigns, redirs, js: null };
}

function scriptStage(fn) {
  return { argv: null, assigns: null, redirs: null, js: fn };
}

function assignmentWord(spec) {
  return new AssignWord(spec);
}

function setPipeStatus(ctx, statuses) {
  const variable = ctx.vars.writable('PIPESTATUS');
  variable.setIndexed(statuses.map(String));
}

async function evaluateBuiltinStage(stageCtx, builtin, argv) {
  const io = new IO(stageCtx);
  let status = 0;
  try {
    status = await builtin.run(stageCtx, argv, io);
  } catch (error) {
    if (error instanceof ShellExit || error instanceof ShellReturn) status = error.status;
    else {
      const shellError = toShellError(error);
      if (!shellError) throw error;
      status = reportBuiltinError(io, shellError);
    }
  }
  return { out: io.outs ?? '', err: io.errs ?? '', status: status ?? 0 };
}

async function runPipeline(ctx, stages, mergeErrors) {
  const count = stages.length;
  const contexts = new Array(count);
  const descriptors = new Array(count);
  const lastpipe = ctx.opts.lastpipe;
  const posts = new Array(count).fill(null);
  for (let i = 0; i < count; i++) {
    const stageCtx = lastpipe && i === count - 1 ? ctx : ctx.subshell();
    contexts[i] = stageCtx;
    descriptors[i] = await stages[i](stageCtx);
    posts[i] = takePost(stageCtx);
  }
  const kinds = new Array(count);
  for (let i = 0; i < count; i++) {
    const stage = descriptors[i];
    if (stage.js) {
      kinds[i] = 'js';
      continue;
    }
    if (stage.argv.length === 0) {
      kinds[i] = 'empty';
      continue;
    }
    const name = String(stage.argv[0]);
    const stageCtx = contexts[i];
    if (stageCtx.funcs.get(name)) {
      kinds[i] = 'js';
      continue;
    }
    const builtin = enabledBuiltin(stageCtx, name);
    if (!builtin) kinds[i] = 'external';
    else if (builtin.stdin) kinds[i] = 'js';
    else {
      checkBuiltinArgs(stage.argv);
      stage.builtin = builtin;
      kinds[i] = 'builtin';
    }
  }

  const statuses = new Array(count).fill(0);
  const tasks = [];
  let input = ctx.fds[0];
  let i = 0;
  while (i < count) {
    let j = i + 1;
    if (kinds[i] !== 'js') while (j < count && kinds[j] !== 'js') j++;
    const last = j === count;
    let writeFd = -1;
    let next = null;
    if (!last) {
      const [readFd, fd] = ops.pipe();
      writeFd = fd;
      next = kinds[j] === 'js' ? { kind: 'stream', fd: readFd, data: EMPTY, pos: 0, eof: false, pipeOwned: true } : { kind: 'adopt', fd: readFd };
    }
    if (kinds[i] === 'js') {
      const index = i;
      const outEntry = last ? null : { kind: 'host', fd: writeFd, pipe: true, buf: null };
      tasks.push(runJsStage(ctx, contexts[i], descriptors[i], input, outEntry, mergeErrors[i]).then(status => {
        statuses[index] = status;
      }));
    } else {
      const plan = ops.plan(ctx.cwd, umaskArg(ctx), ctx.limits === null ? undefined : limitsArg(ctx));
      const captures = new Captures(plan);
      const fds = ctx.fds.slice();
      fds[0] = input;
      if (!last) fds[1] = { kind: 'adopt', fd: writeFd };
      baseFds(plan, fds, captures);
      const failed = [];
      for (let k = i; k < j; k++) {
        const stage = descriptors[k];
        const stageCtx = contexts[k];
        const index = k - i;
        if (kinds[k] === 'empty') ops.native(plan, '', '', 0);
        else if (kinds[k] === 'builtin') {
          if (stageCtx.opts.x) await trace(stageCtx, stage.argv, null);
          const result = await evaluateBuiltinStage(stageCtx, stage.builtin, stage.argv);
          ops.native(plan, encodeOut(result.out), encodeOut(result.err), result.status & 255);
        } else {
          if (stageCtx.opts.x) await trace(stageCtx, stage.argv, null);
          const env = stage.assigns ? stage.assigns.filter(a => !a.a).map(a => [a.n, a.v]) : null;
          externalStage(plan, stageCtx, argvStrings(stage.argv), env && env.length ? env : null);
        }
        stageFds(plan, index, stageCtx, ctx, captures);
        if (mergeErrors[k]) ops.fd(plan, index, FD_DUP, 2, 1);
        if (stage.redirs && !stageRedirs(plan, index, stageCtx, stage.redirs)) failed.push(index);
      }
      const offset = i;
      tasks.push(finishPlan(ctx, plan, captures).then(result => {
        for (const index of failed) result[index] = 1;
        for (let k = 0; k < result.length; k++) statuses[offset + k] = result[k];
      }));
    }
    input = next;
    i = j;
  }
  const settled = await Promise.allSettled(tasks);
  for (const outcome of settled) if (outcome.status === 'rejected') throw outcome.reason;
  let status = statuses[count - 1];
  if (ctx.opts.pipefail) {
    for (let k = count - 1; k >= 0; k--) {
      if (statuses[k] !== 0) {
        status = statuses[k];
        break;
      }
    }
  }
  for (const post of posts) if (post) await runPost(post);
  setPipeStatus(ctx, statuses);
  return (ctx.status = status);
}

async function runJsStage(ctx, stageCtx, stage, input, outEntry, mergeErr) {
  const body = stage.js ? stage.js : child => runCommand(child, stage.argv, stage.assigns, stage.redirs);
  try {
    if (stageCtx === ctx) {
      const saved = ctx.fds;
      ctx.fds = saved.slice();
      ctx.fds[0] = input;
      if (mergeErr) ctx.fds[2] = ctx.fds[1];
      try {
        await body(ctx);
        return ctx.status;
      } finally {
        ctx.fds = saved;
      }
    }
    stageCtx.fds[0] = input;
    if (outEntry) stageCtx.fds[1] = outEntry;
    if (mergeErr) stageCtx.fds[2] = stageCtx.fds[1];
    const status = await executeSubshell(stageCtx, async child => {
      await body(child);
      if (outEntry && outEntry.buf) await flushEntry(outEntry);
    });
    return status;
  } finally {
    if (outEntry) {
      if (outEntry.buf) {
        try {
          await flushEntry(outEntry);
        } catch {}
      }
      ops.close(outEntry.fd);
    }
    if (input && input.pipeOwned) ops.close(input.fd);
  }
}

function handleShellError(ctx, error) {
  const shellError = toShellError(error);
  if (!shellError) throw error;
  ctx.errexitSuppressionDepth = 0;
  errorMessage(ctx, shellError.message);
  if (shellError.fatal) throw new ShellExit(127);
  if (ctx.opts.posix) throw new ShellExit(127);
  ctx.status = shellError.status;
}

const runtimeBindings = {
  AT_INDEX, STAR_INDEX, arithmetic,
  expandFields, expandString, expandPattern, expandRegex, appendInterpolation, get, isset,
  parameterLength, trimPattern, replacePattern, changeCase, sliceParameter, transformParameter,
  resolveIndirectName, parameterNames, arrayKeys, assignParameter, throwParameterError, expandTilde,
  evaluateArithmetic, throwArithmeticError,
  commandSubstitution, fileSubstitution, processSubstitution, resolveRedirectTarget, applyRedirects,
  restoreRedirects,
  runCommand, runPipeline, commandStage, scriptStage, runSubshellGroup, startBackgroundJob,
  startCoprocess, select, defineFunction, checkStatus, returnFromFunction, createReturnSignal,
  setLoopVariable, positionalArguments, assignSpec, assignmentWord, pushTemporaryFrame,
  setTemporaryVariable, popFrame,
  matchCasePattern, matchConditionPattern, matchRegex, testUnary, testBinary, snapshotAliases,
  printSourceLine, now, printTiming, handleShellError
};

export async function execute(fn, values, options) {
  const ctx = Ctx.top(options);
  ctx.root.shellStart = options.shellStart;
  ctx.root.waitForPlan = options.waitForPlan;
  let status;
  try {
    try {
      await fn(runtimeBindings, ctx, values);
      status = ctx.status;
    } catch (error) {
      if (error instanceof ShellExit || error instanceof ShellReturn) status = error.status;
      else {
        const shellError = toShellError(error);
        if (!shellError) throw error;
        await errorMessage(ctx, shellError.message);
        status = shellError.fatal ? 127 : shellError.status;
      }
    }
    if (ctx.trapChain) await ctx.trapChain;
    if (ctx.root.abort) {
      status = ctx.root.abort.status;
      ctx.root.abort = null;
    }
    status = await runExitTrap(ctx, status);
  } finally {
    if (ctx.root.owned) for (const fd of ctx.root.owned) ops.close(fd);
    releaseSignalTraps(ctx.root);
  }
  return {
    stdout: ctx.root.out.bytes(),
    stderr: ctx.root.err.bytes(),
    exitCode: status,
    signalCode: status > 128 ? ctx.root.signal : null
  };
}
