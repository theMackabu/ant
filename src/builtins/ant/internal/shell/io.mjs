// @ant: compact_on_build
import ops from 'ant:internal/shell_ops';
import { encodeOut } from 'ant:internal/shell/bytes';
import { ShellExit } from 'ant:internal/shell/errors';

export function write(ctx, fd, data) {
  const entry = ctx.fds[fd];
  if (!entry) return false;
  if (entry.kind === 'capture') {
    entry.sink.push(data);
    return true;
  }
  if (entry.kind === 'host') {
    if (entry.pipe) {
      if (entry.broken) throw new ShellExit(141);
      entry.buf = entry.buf ? entry.buf + data : data;
      return entry.buf.length >= 65536 ? flushEntry(entry) : true;
    }
    return ops.write(entry.fd, encodeOut(data)).then(r => r === 0);
  }
  return false;
}

export function flushEntry(entry) {
  const previous = entry.flushing;
  const flush = async () => {
    if (previous) await previous;
    const data = entry.buf;
    entry.buf = null;
    if (!data) return true;
    if (entry.broken) throw new ShellExit(141);
    const r = await ops.pwrite(entry.fd, encodeOut(data));
    if (r === 0) return true;
    if (/broken pipe/i.test(r)) {
      entry.broken = true;
      throw new ShellExit(141);
    }
    return false;
  };
  const promise = flush();
  entry.flushing = promise.catch(() => {});
  return promise;
}

export function flushPipes(ctx) {
  let pending = null;
  const fds = ctx.fds;
  for (let fd = 1; fd < fds.length; fd++) {
    const entry = fds[fd];
    if (entry && entry.pipe && entry.buf) {
      const p = flushEntry(entry);
      pending = pending ? pending.then(() => p) : p;
    }
  }
  return pending;
}

export function errorMessage(ctx, message) {
  return write(ctx, 2, `ant:shell: ${message}\n`);
}

export async function fillStream(ctx, entry, delim, minBytes) {
  const flushed = flushPipes(ctx);
  if (flushed) await flushed;
  while (!entry.eof) {
    const available = entry.data.length - entry.pos;
    if (delim >= 0 && available > 0 && entry.data.indexOf(delim, entry.pos) !== -1) return;
    if (minBytes > 0 && available >= minBytes) return;
    const chunk = await ops.pread(entry.fd, 65536);
    if (typeof chunk === 'string' || chunk.length === 0) {
      entry.eof = true;
      return;
    }
    if (available === 0) entry.data = chunk;
    else {
      const merged = new Uint8Array(available + chunk.length);
      merged.set(entry.data.subarray(entry.pos));
      merged.set(chunk, available);
      entry.data = merged;
    }
    entry.pos = 0;
  }
}

export class IO {
  constructor(ctx, merged = false) {
    this.ctx = ctx;
    this.merged = merged;
    this.outs = null;
    this.errs = null;
  }

  out(text) {
    if (this.outs === null) this.outs = text;
    else this.outs += text;
  }

  err(text) {
    const fds = this.ctx.fds;
    if (this.merged || (fds[1] && fds[1] === fds[2])) {
      this.out(text);
      this.errs ??= '';
    } else if (this.errs === null) this.errs = text;
    else this.errs += text;
  }

  error(name, message) {
    this.err(`ant:shell: ${name ? name + ': ' : ''}${message}\n`);
  }

  stdin(fd = 0) {
    return this.ctx.fds[fd];
  }

  flush() {
    const stdout = this.outs;
    const stderr = this.errs;
    this.outs = this.errs = null;
    const ok = stdout === null ? true : write(this.ctx, 1, stdout);
    if (stderr === null || stderr === '') return ok;
    if (typeof ok === 'boolean') return this.flushStderr(stderr, ok);
    return ok.then(success => this.flushStderr(stderr, success));
  }

  flushStderr(text, stdoutOk) {
    const result = write(this.ctx, 2, text);
    return typeof result === 'boolean' ? stdoutOk : result.then(() => stdoutOk);
  }
}
