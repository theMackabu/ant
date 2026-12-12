// @ant: compact_on_build
import fs from 'node:fs';
import ops from 'ant:internal/shell_ops';
import { EMPTY, Sink, encodeOut, toBytes } from 'ant:internal/shell/bytes';
import { ShellError } from 'ant:internal/shell/errors';
import { fields, str } from 'ant:internal/shell/expansion';
import { errorMessage, flushEntry } from 'ant:internal/shell/io';
import { get, setVar } from 'ant:internal/shell/variables';

const FD_OPEN_READ = 0;
const FD_OPEN_WRITE = 1;
const FD_OPEN_APPEND = 2;
const FD_OPEN_READ_WRITE = 3;
export const FD_DUP = 5;
const FD_CLOSE = 6;
const FD_BYTES = 7;
const FD_HOST = 8;
const FD_CAPTURE = 9;
const FD_ADOPT = 10;

export function resolvePath(ctx, path) {
  if (path.startsWith('/')) return path;
  if (process.platform === 'win32' && /^[A-Za-z]:[\\/]/.test(path)) return path;
  return ctx.cwd.endsWith('/') ? ctx.cwd + path : ctx.cwd + '/' + path;
}

const DEV_FD = /^\/dev\/(?:fd\/([0-9]{1,3})|(stdin)|(stdout)|(stderr))$/;

function devFd(path) {
  const m = DEV_FD.exec(path);
  if (!m) return -1;
  if (m[1] !== undefined) return Number(m[1]);
  return m[2] ? 0 : m[3] ? 1 : 2;
}

export function errnoText(error) {
  switch (error && error.code) {
    case 'ENOENT': return 'No such file or directory';
    case 'EACCES': return 'Permission denied';
    case 'EISDIR': return 'Is a directory';
    case 'ENOTDIR': return 'Not a directory';
    case 'EEXIST': return 'File exists';
  }
  return error && error.message ? error.message : String(error);
}

function capitalize(text) {
  return text.charAt(0).toUpperCase() + text.slice(1);
}

function isRegularFile(path) {
  try {
    return fs.statSync(path).isFile();
  } catch {
    return false;
  }
}

function binaryTarget(value) {
  return value instanceof Uint8Array || value instanceof ArrayBuffer || ArrayBuffer.isView(value) ||
    (typeof Blob !== 'undefined' && value instanceof Blob) || (typeof Response !== 'undefined' && value instanceof Response);
}

export function RT(ctx, segs) {
  if (segs.length === 2 && segs[0] === 4 && binaryTarget(segs[1])) return segs[1];
  const out = fields(ctx, segs, []);
  if (out.length !== 1) {
    errorMessage(ctx, `${str(ctx, segs) || '""'}: ambiguous redirect`);
    return null;
  }
  return out[0];
}

export async function readBytes(path) {
  return fs.promises.readFile(path);
}

function processUmask() {
  return typeof process.umask === 'function' ? process.umask() : 0o022;
}

export function limitsArg(ctx) {
  const list = [];
  for (const [index, [soft]] of ctx.limits) list.push(index, soft);
  return list;
}

export function umaskArg(ctx) {
  return ctx.umask === processUmask() ? undefined : ctx.umask;
}

function redirFd(ctx, fdArg, name, fallback) {
  if (name) {
    const fd = allocFd(ctx);
    setVar(ctx, name, undefined, String(fd));
    return fd;
  }
  return fdArg < 0 ? fallback : fdArg;
}

export async function redir(ctx, redirs) {
  const post = takePost(ctx);
  const saved = ctx.fds.slice();
  const owned = [];
  const closed = [];
  const fills = [];
  const fail = async message => {
    for (const fd of owned) ops.close(fd);
    ctx.fds = saved;
    if (post) await runPost(post);
    if (message) await errorMessage(ctx, message);
    ctx.status = 1;
    return null;
  };
  for (const [op, fdArg, target, name] of redirs) {
    if (target === null) return fail(null);
    switch (op) {
      case '<': {
        const fd = redirFd(ctx, fdArg, name, 0);
        if (typeof target === 'object') {
          ctx.fds[fd] = { k: 'bytes', data: await binaryBytes(target), pos: 0 };
          break;
        }
        const dev = devFd(target);
        if (dev >= 0) {
          if (!ctx.fds[dev]) return fail(`${dev}: Bad file descriptor`);
          ctx.fds[fd] = ctx.fds[dev];
          break;
        }
        try {
          ctx.fds[fd] = { k: 'bytes', data: await readBytes(resolvePath(ctx, target)), pos: 0 };
        } catch (error) {
          return fail(`${target}: ${errnoText(error)}`);
        }
        break;
      }
      case '>':
      case '>|':
      case '>>':
      case '<>':
      case '&>':
      case '&>>': {
        const both = op === '&>' || op === '&>>';
        const fd = both ? 1 : redirFd(ctx, fdArg, name, op === '<>' ? 0 : 1);
        if (typeof target === 'object') {
          if (!(target instanceof Uint8Array || target instanceof ArrayBuffer || ArrayBuffer.isView(target))) return fail('redirection target must be a buffer');
          const sink = new Sink();
          const entry = { k: 'cap', sink };
          ctx.fds[fd] = entry;
          if (both) ctx.fds[2] = entry;
          fills.push({ sink, target });
          break;
        }
        const dev = devFd(target);
        if (dev >= 0) {
          if (!ctx.fds[dev]) return fail(`${dev}: Bad file descriptor`);
          ctx.fds[fd] = ctx.fds[dev];
          if (both) ctx.fds[2] = ctx.fds[dev];
          break;
        }
        const path = resolvePath(ctx, target);
        let kind = op === '>>' || op === '&>>' ? FD_OPEN_APPEND : op === '<>' ? FD_OPEN_READ_WRITE : FD_OPEN_WRITE;
        if ((op === '>' || op === '&>') && ctx.opts.C && isRegularFile(path)) return fail(`${target}: cannot overwrite existing file`);
        const opened = await ops.open(path, kind, umaskArg(ctx));
        if (typeof opened === 'string') return fail(`${target}: ${capitalize(opened)}`);
        owned.push(opened);
        const entry = { k: 'host', fd: opened };
        ctx.fds[fd] = entry;
        if (both) ctx.fds[2] = entry;
        break;
      }
      case '>&':
      case '<&': {
        let fd;
        if (name && target === '-') {
          const value = get(ctx, name);
          if (!/^[0-9]+$/.test(value)) return fail(`${name}: Bad file descriptor`);
          fd = Number(value);
        } else fd = redirFd(ctx, fdArg, name, op === '>&' ? 1 : 0);
        if (target === '-') {
          if (ctx.fds[fd]) closed.push(ctx.fds[fd]);
          ctx.fds[fd] = null;
          break;
        }
        if (/^[0-9]+$/.test(target)) {
          const src = Number(target);
          if (src > 255 || !ctx.fds[src]) return fail(`${target}: Bad file descriptor`);
          ctx.fds[fd] = ctx.fds[src];
          break;
        }
        if (op === '>&' && fdArg < 0 && !name) {
          const path = resolvePath(ctx, target);
          const opened = await ops.open(path, FD_OPEN_WRITE, umaskArg(ctx));
          if (typeof opened === 'string') return fail(`${target}: ${capitalize(opened)}`);
          owned.push(opened);
          const entry = { k: 'host', fd: opened };
          ctx.fds[1] = entry;
          ctx.fds[2] = entry;
          break;
        }
        return fail(`${target}: ambiguous redirect`);
      }
      case '<<':
      case '<<<': {
        const fd = redirFd(ctx, fdArg, name, 0);
        ctx.fds[fd] = { k: 'bytes', data: toBytes(target), pos: 0 };
        break;
      }
    }
  }
  return { saved, owned, closed, post, fills };
}

export function needsShellRedirs(redirs) {
  for (const [op, fd, target, name] of redirs) {
    if (name || fd > 9 || (target !== null && typeof target === 'object')) return true;
    if ((op === '>&' || op === '<&') && /^[0-9]+$/.test(target) && Number(target) > 9) return true;
    if (devFd(target) > 9) return true;
  }
  return false;
}

export async function makePermanent(ctx, token) {
  const owned = (ctx.root.owned ??= new Set());
  for (const fd of token.owned) owned.add(fd);
  for (let i = 0; i < ctx.fds.length; i++) {
    const e = ctx.fds[i];
    if (e && e.k === 'host' && token.owned.includes(e.fd)) e.rootOwned = true;
  }
  for (const e of token.closed) {
    if (!e.rootOwned || ctx.fds.includes(e)) continue;
    if (e.pipe && e.buf) {
      try {
        await flushEntry(e);
      } catch {}
    }
    ops.close(e.fd);
    owned.delete(e.fd);
  }
}

async function binaryBytes(value) {
  if (value instanceof Uint8Array) return value;
  if (value instanceof ArrayBuffer) return new Uint8Array(value);
  if (ArrayBuffer.isView(value)) return new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
  return new Uint8Array(await value.arrayBuffer());
}

export async function unredir(ctx, token) {
  for (const fd of token.owned) ops.close(fd);
  ctx.fds = token.saved;
  if (token.fills) {
    for (const { sink, target } of token.fills) {
      const bytes = sink.bytes();
      const view = target instanceof ArrayBuffer ? new Uint8Array(target) : new Uint8Array(target.buffer, target.byteOffset, target.byteLength);
      view.set(bytes.subarray(0, view.length));
    }
  }
  if (token.post) {
    const status = ctx.status;
    await runPost(token.post);
    ctx.status = status;
  }
}

export function stageRedirs(plan, stage, ctx, redirs) {
  for (const [op, fdArg, target] of redirs) {
    if (target === null) return false;
    if (typeof target === 'object') {
      if (op === '<' && (target instanceof ArrayBuffer || ArrayBuffer.isView(target))) {
        const bytes = target instanceof ArrayBuffer ? new Uint8Array(target) : new Uint8Array(target.buffer, target.byteOffset, target.byteLength);
        ops.fd(plan, stage, FD_BYTES, fdArg < 0 ? 0 : fdArg, -1, bytes);
        continue;
      }
      errorMessage(ctx, 'buffer redirections inside a pipeline require a buffer source on stdin');
      return false;
    }
    switch (op) {
      case '<': {
        const fd = fdArg < 0 ? 0 : fdArg;
        const dev = devFd(target);
        if (dev >= 0) ops.fd(plan, stage, FD_DUP, fd, dev);
        else ops.fd(plan, stage, FD_OPEN_READ, fd, -1, resolvePath(ctx, target));
        break;
      }
      case '>':
      case '>|':
      case '>>':
      case '<>':
      case '&>':
      case '&>>': {
        const both = op === '&>' || op === '&>>';
        const fd = both ? 1 : fdArg < 0 ? (op === '<>' ? 0 : 1) : fdArg;
        const dev = devFd(target);
        if (dev >= 0) {
          ops.fd(plan, stage, FD_DUP, fd, dev);
        } else {
          const path = resolvePath(ctx, target);
          let kind = op === '>>' || op === '&>>' ? FD_OPEN_APPEND : op === '<>' ? FD_OPEN_READ_WRITE : FD_OPEN_WRITE;
          if ((op === '>' || op === '&>') && ctx.opts.C && isRegularFile(path)) {
            errorMessage(ctx, `${target}: cannot overwrite existing file`);
            return false;
          }
          ops.fd(plan, stage, kind, fd, -1, path);
        }
        if (both) ops.fd(plan, stage, FD_DUP, 2, 1);
        break;
      }
      case '>&':
      case '<&': {
        const fd = fdArg < 0 ? (op === '>&' ? 1 : 0) : fdArg;
        if (target === '-') ops.fd(plan, stage, FD_CLOSE, fd, -1);
        else if (/^[0-9]$/.test(target)) ops.fd(plan, stage, FD_DUP, fd, Number(target));
        else if (op === '>&' && fdArg < 0) {
          ops.fd(plan, stage, FD_OPEN_WRITE, 1, -1, resolvePath(ctx, target));
          ops.fd(plan, stage, FD_DUP, 2, 1);
        } else {
          errorMessage(ctx, `${target}: ${/^[0-9]+$/.test(target) ? 'Bad file descriptor' : 'ambiguous redirect'}`);
          return false;
        }
        break;
      }
      case '<<':
      case '<<<':
        ops.fd(plan, stage, FD_BYTES, fdArg < 0 ? 0 : fdArg, -1, encodeOut(target));
        break;
    }
  }
  return true;
}

export class Captures {
  constructor(plan) {
    this.plan = plan;
    this.map = new Map();
  }

  index(sink) {
    let i = this.map.get(sink);
    if (i === undefined) {
      i = ops.capture(this.plan);
      this.map.set(sink, i);
    }
    return i;
  }

  deliver(result) {
    for (const [sink, i] of this.map) {
      const bytes = result.captures[i];
      if (bytes && bytes.length) sink.push(bytes);
    }
  }
}

export function stageFds(plan, stage, s, ctx, caps) {
  for (let fd = 3; fd < 10; fd++) {
    const e = s.fds[fd];
    if (e === ctx.fds[fd]) continue;
    if (!e) ops.fd(plan, stage, FD_CLOSE, fd, -1);
    else entryFd(plan, stage, fd, e, caps);
  }
}

export function baseFds(plan, fds, caps) {
  for (let fd = 0; fd < 10; fd++) {
    const e = fds[fd];
    if (e) entryFd(plan, -1, fd, e, caps);
  }
}

function entryFd(plan, stage, fd, e, caps) {
  switch (e.k) {
    case 'cap':
      ops.fd(plan, stage, FD_CAPTURE, fd, caps.index(e.sink));
      break;
    case 'host':
      ops.fd(plan, stage, FD_HOST, fd, e.fd);
      break;
    case 'stream':
      if (e.pos < e.data.length) {
        ops.fd(plan, stage, FD_BYTES, fd, e.eof ? -1 : e.fd, e.data.subarray(e.pos));
        e.data = EMPTY;
        e.pos = 0;
      } else if (e.eof) ops.fd(plan, stage, FD_BYTES, fd, -1, EMPTY);
      else ops.fd(plan, stage, FD_HOST, fd, e.fd);
      break;
    case 'adopt':
      ops.fd(plan, stage, FD_ADOPT, fd, e.fd);
      break;
    case 'bytes': {
      const data = e.pos ? e.data.subarray(e.pos) : e.data;
      e.pos = e.data.length;
      ops.fd(plan, stage, FD_BYTES, fd, -1, data);
      break;
    }
  }
}

export async function runPost(pending) {
  for (const cleanup of pending) await cleanup();
}

export function takePost(ctx) {
  const pending = ctx.post;
  ctx.post = null;
  return pending;
}

export function allocFd(ctx, from = 10) {
  for (let fd = from; fd < 256; fd++) if (!ctx.fds[fd]) return fd;
  throw new ShellError('no free file descriptors');
}
