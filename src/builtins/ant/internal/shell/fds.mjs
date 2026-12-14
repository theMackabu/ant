// @ant: compact_on_build
import ops from 'ant:internal/shell_ops';
import { EMPTY } from 'ant:internal/shell/bytes';
import { windows } from 'ant:internal/shell/context';

export const FD_OPEN_READ = 0;
export const FD_OPEN_WRITE = 1;
export const FD_OPEN_APPEND = 2;
export const FD_OPEN_READ_WRITE = 3;
export const FD_DUP = 5;
export const FD_CLOSE = 6;
export const FD_BYTES = 7;
export const FD_HOST = 8;
export const FD_CAPTURE = 9;
export const FD_ADOPT = 10;

export function resolvePath(ctx, path) {
  if (windows) return windows.resolve(ctx.cwd, path);
  if (path.startsWith('/')) return path;
  return ctx.cwd.endsWith('/') ? ctx.cwd + path : ctx.cwd + '/' + path;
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

export function stageFds(plan, stage, stageCtx, ctx, caps) {
  for (let fd = 3; fd < 10; fd++) {
    const entry = stageCtx.fds[fd];
    if (entry === ctx.fds[fd]) continue;
    if (!entry) ops.fd(plan, stage, FD_CLOSE, fd, -1);
    else entryFd(plan, stage, fd, entry, caps);
  }
}

export function baseFds(plan, fds, caps) {
  for (let fd = 0; fd < 10; fd++) {
    const entry = fds[fd];
    if (entry) entryFd(plan, -1, fd, entry, caps);
  }
}

function entryFd(plan, stage, fd, entry, caps) {
  switch (entry.kind) {
    case 'capture':
      ops.fd(plan, stage, FD_CAPTURE, fd, caps.index(entry.sink));
      break;
    case 'host':
      ops.fd(plan, stage, FD_HOST, fd, entry.fd);
      break;
    case 'stream':
      if (entry.pos < entry.data.length) {
        ops.fd(plan, stage, FD_BYTES, fd, entry.eof ? -1 : entry.fd, entry.data.subarray(entry.pos));
        entry.data = EMPTY;
        entry.pos = 0;
      } else if (entry.eof) ops.fd(plan, stage, FD_BYTES, fd, -1, EMPTY);
      else ops.fd(plan, stage, FD_HOST, fd, entry.fd);
      break;
    case 'adopt':
      ops.fd(plan, stage, FD_ADOPT, fd, entry.fd);
      break;
    case 'bytes': {
      const data = entry.pos ? entry.data.subarray(entry.pos) : entry.data;
      entry.pos = entry.data.length;
      ops.fd(plan, stage, FD_BYTES, fd, -1, data);
      break;
    }
  }
}
